"""Measure the fast QRS-onset trigger against the annotated R waves (cudb,
normal-rhythm windows only). Latency = trigger sample - annotated R sample.
A synchronised shock must follow the R wave within 60 ms (IEC 60601-2-4).
Usage: python -I tools/sync_latency.py
"""
import csv, glob, os, subprocess, tempfile
import numpy as np
import wfdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
lab = {}
with open(os.path.join(ROOT, 'data', 'prepared', 'labels.csv')) as f:
    for r in csv.DictReader(f):
        if r['db'] == 'cudb' and r['rhythm'] == 'N':
            lab.setdefault(r['record'], []).append(int(r['start_sample']))
lat, missed, total, extra = [], 0, 0, 0
tmp = tempfile.mkdtemp()
for hea in sorted(glob.glob(os.path.join(ROOT, 'data', 'cudb', '*.hea'))):
    rec = os.path.basename(hea)[:-4]
    ann = wfdb.rdann(hea[:-4], 'atr')
    ref = np.array([s for s, sym in zip(ann.sample, ann.symbol) if sym == 'N'])
    on_path = os.path.join(tmp, 'on.csv')
    subprocess.run([os.path.join(ROOT, 'build', 'featdump'),
                    os.path.join(ROOT, 'data', 'prepared', f'cudb_{rec}.raw'), os.devnull, on_path],
                   check=True, capture_output=True)
    on = np.loadtxt(on_path, ndmin=1).astype(int)
    for st in lab.get(rec, []):
        R = ref[(ref >= st + 40) & (ref < st + 960)]
        O = on[(on >= st) & (on < st + 1000)]
        for r in R:
            total += 1
            near = O[(O >= r - 40) & (O <= r + 40)]
            if len(near):
                lat.append((near[np.argmin(np.abs(near - r))] - r) * 4)  # ms
            else:
                missed += 1
        extra += sum(1 for o in O if not np.any(np.abs(R - o) <= 40))
lat = np.array(lat)
print(f'beats: {total}  triggered: {len(lat)} ({len(lat)/total:.1%})  missed: {missed}  extra triggers: {extra}')
print(f'latency after R (ms): median {np.median(lat):.0f}  p95 {np.percentile(lat,95):.0f}  '
      f'p99 {np.percentile(lat,99):.0f}  max {lat.max():.0f}  min {lat.min():.0f}')
print(f'within 60 ms: {(lat <= 60).mean():.1%}')
