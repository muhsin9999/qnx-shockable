"""Convert PhysioNet records into raw streams plus 4-second window labels.

Output (in data/prepared/):
  <db>_<rec>.raw   int16 little-endian samples in microvolts, 250 Hz, channel 0
  labels.csv       db,record,window_index,start_sample,label,rhythm
                   label: S = shockable, N = non-shockable
                   Windows that mix rhythms or contain noise are left out.

Shockable rhythms: ventricular fibrillation (VF, VFIB), ventricular flutter (VFL)
and ventricular tachycardia (VT), the usual convention in AED-algorithm studies.
"""
import csv
import glob
import os
import sys

import numpy as np
import wfdb

FS = 250
WIN = 4 * FS
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'data')
OUT = os.path.join(ROOT, 'prepared')
SHOCKABLE = {'VF', 'VFIB', 'VFL', 'VT'}


def rhythm_per_sample_vfdb(ann, n):
    """vfdb: '+' annotations carry the rhythm that starts at that sample."""
    lab = np.array(['?'] * n, dtype=object)
    cur, start = '?', 0
    for s, sym, aux in zip(ann.sample, ann.symbol, ann.aux_note):
        if sym == '+' and aux.strip('\x00').startswith('('):
            lab[start:s] = cur
            cur, start = aux.strip('\x00')[1:], s
    lab[start:] = cur
    return lab


def rhythm_per_sample_cudb(ann, n):
    """cudb: '[' and ']' bound VF episodes; '+' carries other rhythms; '~' marks noise."""
    lab = np.array(['N'] * n, dtype=object)
    base, base_start = 'N', 0
    events = sorted(zip(ann.sample, ann.symbol, ann.aux_note))
    vf_start = None
    for s, sym, aux in events:
        aux = aux.strip('\x00')
        if sym == '+' and aux.startswith('('):
            lab[base_start:s] = base
            base, base_start = aux[1:], s
        elif sym == '[':
            lab[base_start:s] = base
            vf_start = s
        elif sym == ']':
            if vf_start is None:
                vf_start = 0
            lab[vf_start:s] = 'VF'
            vf_start = None
            base_start = s
    if vf_start is not None:
        lab[base_start:vf_start] = base
        lab[vf_start:] = 'VF'
    else:
        lab[base_start:] = base
    # Noise marks: drop the 4 s around each '~' (quality change) annotation.
    for s, sym in zip(ann.sample, ann.symbol):
        if sym == '~':
            lab[max(0, s - WIN):min(n, s + WIN)] = 'NOISE'
    return lab


def main():
    os.makedirs(OUT, exist_ok=True)
    rows = []
    for db in ('cudb', 'vfdb'):
        for hea in sorted(glob.glob(os.path.join(ROOT, db, '*.hea'))):
            rec = os.path.basename(hea)[:-4]
            path = hea[:-4]
            sig, fields = wfdb.rdsamp(path, channels=[0])
            x = sig[:, 0]
            x = np.nan_to_num(x, nan=0.0)
            uv = np.clip(np.round(x * 1000.0), -32768, 32767).astype('<i2')
            uv.tofile(os.path.join(OUT, f'{db}_{rec}.raw'))
            ann = wfdb.rdann(path, 'atr')
            n = len(x)
            lab = (rhythm_per_sample_cudb if db == 'cudb' else rhythm_per_sample_vfdb)(ann, n)
            for w in range(n // WIN):
                seg = lab[w * WIN:(w + 1) * WIN]
                first = seg[0]
                if first in ('?', 'NOISE') or not np.all(seg == first):
                    continue
                rows.append((db, rec, w, w * WIN, 'S' if first in SHOCKABLE else 'N', first))
    with open(os.path.join(OUT, 'labels.csv'), 'w', newline='') as f:
        wr = csv.writer(f)
        wr.writerow(['db', 'record', 'window_index', 'start_sample', 'label', 'rhythm'])
        wr.writerows(rows)
    from collections import Counter
    print('windows:', len(rows))
    print('by label:', Counter(r[4] for r in rows))
    print('by rhythm:', Counter(r[5] for r in rows))
    return 0


if __name__ == '__main__':
    sys.exit(main())
