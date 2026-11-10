"""Run the C engine over every prepared record, then train and score the
shock / no-shock classifier (gradient-boosted decision trees).

Honest scoring:
  * 5-fold cross-validation grouped by PATIENT RECORD, so a recording is
    never in both the training and the test set.
  * A decision uses 8 seconds of ECG: the mean shock probability of two
    consecutive 4-second windows, as the C engine does.
  * Cross-database check: train on one database, test on the other.
The final model (written to src/engine/shock_model.h) is trained on all data;
the reported accuracy comes only from held-out data.

Usage: python -I tools/train.py [--write]
Needs: numpy, scikit-learn (training only; the C engine has no dependencies).
"""
import collections
import csv
import glob
import json
import os
import subprocess
import sys

import numpy as np
from sklearn.ensemble import GradientBoostingClassifier

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..'))
PREP = os.path.join(ROOT, 'data', 'prepared')
FEATDUMP = os.path.join(ROOT, 'build', 'featdump')
MODEL_H = os.path.join(ROOT, 'src', 'engine', 'shock_model.h')
RESULTS = os.path.join(ROOT, 'results')

THRESHOLD = 0.5
VF = ['VF', 'VFIB', 'VFL']
VT = ['VT']
NSR = ['N', 'NSR']
AHA = {'VF_sensitivity': 0.90, 'VT_sensitivity': 0.75,
       'NSR_specificity': 0.99, 'other_nonshockable_specificity': 0.95}


def make_model():
    return GradientBoostingClassifier(n_estimators=200, max_depth=3, learning_rate=0.05,
                                      subsample=0.8, random_state=0)


def run_engine():
    feats, names = {}, None
    for raw in sorted(glob.glob(os.path.join(PREP, '*.raw'))):
        key = os.path.basename(raw)[:-4]
        out = subprocess.run([FEATDUMP, raw], check=True, capture_output=True, text=True).stdout
        rows = list(csv.reader(out.splitlines()))
        hdr = rows[0]
        names = hdr[1:hdr.index('p_window')]
        for r in rows[1:]:
            feats[(key, int(r[0]))] = ([float(v) for v in r[1:1 + len(names)]],
                                       float(r[hdr.index('p_window')]),
                                       float(r[hdr.index('p_decision')]))
    return names, feats


def load_dataset(feats):
    X, y, rhythm, group, start, pc = [], [], [], [], [], []
    with open(os.path.join(PREP, 'labels.csv')) as f:
        for r in csv.DictReader(f):
            k = (f"{r['db']}_{r['record']}", int(r['start_sample']))
            if k not in feats:
                continue
            X.append(feats[k][0])
            pc.append(feats[k][1])
            y.append(1 if r['label'] == 'S' else 0)
            rhythm.append(r['rhythm'])
            group.append(k[0])
            start.append(k[1])
    return (np.array(X), np.array(y), np.array(rhythm), np.array(group),
            np.array(start), np.array(pc))


def pairs(group, start, rhythm):
    """Index pairs (a, b) of consecutive windows with the same rhythm label."""
    idx = {(g, s): i for i, (g, s) in enumerate(zip(group, start))}
    a, b = [], []
    for i, (g, s) in enumerate(zip(group, start)):
        j = idx.get((g, s + 1000))
        if j is not None and rhythm[j] == rhythm[i]:
            a.append(i)
            b.append(j)
    return np.array(a), np.array(b)


def metrics(pred, y, rhythm):
    def rate(mask, want):
        n = int(mask.sum())
        return (float((pred[mask] == want).mean()) if n else float('nan')), n
    return {
        'shockable_sensitivity': rate(y == 1, 1),
        'VF_sensitivity': rate(np.isin(rhythm, VF), 1),
        'VT_sensitivity': rate(np.isin(rhythm, VT), 1),
        'nonshockable_specificity': rate(y == 0, 0),
        'NSR_specificity': rate(np.isin(rhythm, NSR), 0),
        'other_nonshockable_specificity': rate((y == 0) & ~np.isin(rhythm, NSR), 0),
    }


def report(m, title):
    print(f'\n{title}')
    for k, (v, n) in m.items():
        goal = AHA.get(k)
        tag = '' if goal is None else f'  AHA goal >{goal:.0%}' + ('  MET' if v > goal else '  not met')
        print(f'  {k:32s} {v:7.2%}  (n={n}){tag}')


def export(model, names):
    """Write the trees as flat C arrays. raw = init + lr * sum(leaf values)."""
    feat, thr, left, right, val, roots = [], [], [], [], [], []
    for est in model.estimators_[:, 0]:
        t = est.tree_
        base = len(feat)
        roots.append(base)
        for n in range(t.node_count):
            leaf = t.children_left[n] == -1
            feat.append(-1 if leaf else int(t.feature[n]))
            thr.append(0.0 if leaf else float(t.threshold[n]))
            left.append(-1 if leaf else base + int(t.children_left[n]))
            right.append(-1 if leaf else base + int(t.children_right[n]))
            val.append(float(t.value[n][0][0]) if leaf else 0.0)
    prior = model.init_.class_prior_[1]
    init = float(np.log(prior / (1 - prior)))

    def arr(a, fmt):
        out, line = [], []
        for v in a:
            line.append(fmt(v))
            if len(line) == 10:
                out.append('    ' + ', '.join(line) + ',')
                line = []
        if line:
            out.append('    ' + ', '.join(line) + ',')
        return '\n'.join(out)

    with open(MODEL_H, 'w') as f:
        f.write('/* Generated by tools/train.py - do not edit by hand.\n'
                ' * Gradient-boosted decision trees trained on PhysioNet cudb + vfdb.\n'
                f' * Features: {", ".join(names)}.\n'
                ' * NOT A MEDICAL DEVICE. */\n'
                '#ifndef SHOCK_MODEL_H\n#define SHOCK_MODEL_H\n#include <stdint.h>\n'
                f'#define SHOCK_THRESHOLD {THRESHOLD}f\n'
                f'#define SHOCK_NTREES {len(roots)}\n'
                f'#define SHOCK_NNODES {len(feat)}\n'
                f'static const float SHOCK_INIT = {init:.9e}f;\n'
                f'static const float SHOCK_LR = {model.learning_rate:.9e}f;\n'
                f'static const int16_t SHOCK_ROOT[SHOCK_NTREES] = {{\n{arr(roots, str)}\n}};\n'
                f'static const int8_t SHOCK_FEAT[SHOCK_NNODES] = {{\n{arr(feat, str)}\n}};\n'
                f'static const double SHOCK_THR[SHOCK_NNODES] = {{\n{arr(thr, lambda v: f"{v:.17g}")}\n}};\n'
                f'static const int16_t SHOCK_LEFT[SHOCK_NNODES] = {{\n{arr(left, str)}\n}};\n'
                f'static const int16_t SHOCK_RIGHT[SHOCK_NNODES] = {{\n{arr(right, str)}\n}};\n'
                f'static const float SHOCK_VAL[SHOCK_NNODES] = {{\n{arr(val, lambda v: f"{v:.9e}f")}\n}};\n'
                '#endif\n')


def main():
    write = '--write' in sys.argv
    names, feats = run_engine()
    X, y, rhythm, group, start, p_c = load_dataset(feats)
    a, b = pairs(group, start, rhythm)
    print(f'windows: {len(y)}  shockable: {int(y.sum())}  records: {len(set(group))}  '
          f'8-second decisions: {len(a)}')

    recs = np.array(sorted(set(group)))
    rng = np.random.default_rng(7)
    rng.shuffle(recs)
    p = np.zeros(len(y))
    for fr in np.array_split(recs, 5):
        te = np.isin(group, fr)
        p[te] = make_model().fit(X[~te], y[~te]).predict_proba(X[te])[:, 1]
    p8 = (p[a] + p[b]) / 2
    cv = metrics((p8 >= THRESHOLD).astype(int), y[a], rhythm[a])
    report(cv, 'Held-out accuracy, 8-second decisions (5-fold, grouped by patient record):')

    nsr = np.isin(rhythm[a], NSR)
    fp = collections.Counter(group[a][nsr & (p8 >= THRESHOLD)])
    tot = collections.Counter(group[a][nsr])
    print('  normal-rhythm false alarms by record:',
          ', '.join(f'{r} {c}/{tot[r]}' for r, c in fp.most_common(5)))

    cross = {}
    for tr_db, te_db in (('vfdb', 'cudb'), ('cudb', 'vfdb')):
        tr = np.array([g.startswith(tr_db) for g in group])
        pp = np.zeros(len(y))
        pp[~tr] = make_model().fit(X[tr], y[tr]).predict_proba(X[~tr])[:, 1]
        sel = ~tr[a]
        m = metrics((((pp[a] + pp[b]) / 2)[sel] >= THRESHOLD).astype(int), y[a][sel], rhythm[a][sel])
        cross[f'train_{tr_db}_test_{te_db}'] = m
        report(m, f'Trained on {tr_db}, tested on {te_db}:')

    final = make_model().fit(X, y)
    print('\nfeature importance:')
    for n_, w in sorted(zip(names, final.feature_importances_), key=lambda t: -t[1]):
        print(f'  {n_:9s} {w:.3f}')

    # Parity check: the C engine's own probabilities against scikit-learn's.
    if not np.allclose(p_c, 0.5):
        diff = np.abs(p_c - final.predict_proba(X)[:, 1]).max()
        print(f'\nC engine vs scikit-learn, max probability difference: {diff:.2e}')

    if write:
        export(final, names)
        os.makedirs(RESULTS, exist_ok=True)
        with open(os.path.join(RESULTS, 'accuracy.json'), 'w') as f:
            json.dump({
                'method': '5-fold cross-validation grouped by record; 8-second decisions '
                          '(mean of two 4-second window probabilities); threshold 0.5',
                'databases': ['PhysioNet cudb (35 records)', 'PhysioNet vfdb (22 records)'],
                'cross_validation': {k: {'value': v, 'n': n} for k, (v, n) in cv.items()},
                'cross_database': {t: {k: {'value': v, 'n': n} for k, (v, n) in m.items()}
                                   for t, m in cross.items()},
                'normal_rhythm_false_alarms_by_record': dict(fp.most_common()),
                'aha_goals': AHA,
                'features': names,
            }, f, indent=2)
        print(f'\nwrote {MODEL_H} and results/accuracy.json')
    return 0


if __name__ == '__main__':
    sys.exit(main())
