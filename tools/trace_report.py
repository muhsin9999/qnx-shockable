"""
Turn QNX kernel traces (tracelogger .kev files) into evidence.

For each trace this reads the scheduler events printed by QNX's traceprinter
and measures, for every time the analyser became ready (its sample arrived
from /dev/ecg0), how long it waited before a CPU ran it. It also draws a
timeline of which process held each CPU.

Usage (needs the QNX SDP environment for traceprinter):
    source ~/qnx800/qnxsdp-env.sh
    python -I tools/trace_report.py results/trace/rt-load.kev results/trace/naive-load.kev

Writes results/trace/report.json and results/trace/timeline.png.
"""
import json
import os
import re
import subprocess
import sys

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Patch

EV = re.compile(r't:(0x[0-9a-f]+) CPU:(\d+) THREAD\s+:(THRUNNING|THREADY)\s+pid:(\d+) tid:(\d+) priority:(\d+)')
NAME = re.compile(r'PROCCREATE_NAME')


def parse(kev):
    txt = subprocess.run(['traceprinter', '-f', kev], capture_output=True, text=True, check=True).stdout
    cps = int(re.search(r'TRACE_CYCLES_PER_SEC:: (\d+)', txt).group(1))
    names = {}
    lines = txt.splitlines()
    for i, l in enumerate(lines):
        if NAME.search(l):
            pid = re.search(r'pid:(\d+)', lines[i + 2])
            nm = re.search(r'name:(\S+)', lines[i + 3])
            if pid and nm:
                names[int(pid.group(1))] = os.path.basename(nm.group(1))
    events = []
    for l in lines:
        m = EV.search(l)
        if m:
            t, cpu, kind, pid, tid, prio = m.groups()
            events.append((int(t, 16), int(cpu), kind, int(pid), int(tid), int(prio)))
    events.sort()
    return cps, names, events


def analyse(kev):
    cps, names, events = parse(kev)
    t0 = events[0][0]
    us = lambda c: (c - t0) / cps * 1e6
    ana = {p for p, n in names.items() if n == 'shockable'}
    # wait = analyser READY -> analyser RUNNING
    waits, ready_at, pairs = [], {}, []
    running = {}          # cpu -> (start_us, pid, prio)
    spans = []            # (cpu, start, end, pid, prio)
    for c, cpu, kind, pid, tid, prio in events:
        t = us(c)
        if kind == 'THREADY' and pid in ana:
            ready_at.setdefault((pid, tid), t)
        if kind == 'THRUNNING':
            if (pid, tid) in ready_at:
                r = ready_at.pop((pid, tid))
                waits.append(t - r)
                pairs.append((r, t))
            if cpu in running:
                s, p, pr = running[cpu]
                spans.append((cpu, s, t, p, pr))
            running[cpu] = (t, pid, prio)
    waits.sort()
    pct = lambda q: waits[min(len(waits) - 1, int(q * len(waits)))] if waits else None
    stats = {
        'trace': os.path.basename(kev),
        'analyser_wakeups': len(waits),
        'wait_us_median': round(pct(0.5), 1) if waits else None,
        'wait_us_p99': round(pct(0.99), 1) if waits else None,
        'wait_us_max': round(waits[-1], 1) if waits else None,
        'waits_over_4ms': sum(w > 4000 for w in waits),
    }
    return stats, spans, names, pairs


COLOURS = {'shockable': '#E8501A', 'ecg-adc': '#16181D', 'hog': '#CFC9BC', 'telemetry': '#7A8CA5'}


MIN_W = 120   # µs: short runs are widened to this so they stay visible


def draw(ax, spans, names, pairs, title, start_us, width_us=40000):
    # background load first, then the short real-time runs on top
    for layer in (0, 1):
        for cpu, s, e, pid, prio in spans:
            if e < start_us or s > start_us + width_us:
                continue
            n = names.get(pid, '')
            key = n in ('shockable', 'ecg-adc')
            if key != bool(layer):
                continue
            col = COLOURS.get(n, '#F1EEE6' if pid == 1 else '#E2DDD1')
            x0 = max(s, start_us) - start_us
            w = min(e, start_us + width_us) - max(s, start_us)
            if key:
                w = max(w, MIN_W)
            ax.broken_barh([(x0, w)], (cpu * 10 + 1, 8), facecolors=col, edgecolor='none')
    # top row: each analyser wait, from 'sample ready' to 'running'
    for r, t in pairs:
        if t < start_us or r > start_us + width_us:
            continue
        a, b = r - start_us, t - start_us
        ax.plot([a, max(b, a + MIN_W)], [25, 25], color='#E8501A', lw=3, solid_capstyle='butt')
        ax.plot([a], [25], marker='|', color='#16181D', ms=10)
    for k in range(0, int(width_us / 4000) + 1):          # sample arrivals every 4 ms
        ax.axvline(k * 4000, color='#E8501A', lw=0.6, ls=':', alpha=0.6)
    ax.set_yticks([5, 15, 25]); ax.set_yticklabels(['CPU 0', 'CPU 1', 'Analyser wait'])
    ax.set_xlim(0, width_us); ax.set_ylim(0, 30)
    ax.set_xticks(range(0, width_us + 1, 4000)); ax.set_xticklabels([f'{x // 1000} ms' for x in range(0, width_us + 1, 4000)])
    ax.set_title(title, loc='left', fontsize=11, fontweight='bold')
    for s in ('top', 'right'):
        ax.spines[s].set_visible(False)


def main(kevs):
    out = os.path.join(os.path.dirname(kevs[0]))
    report, panels = [], []
    for kev in kevs:
        stats, spans, names, pairs = analyse(kev)
        report.append(stats)
        # a 40 ms window that starts at an analyser wake-up, 300 ms in
        ana_runs = [s for (_, s, _, p, _) in spans if names.get(p) == 'shockable' and s > 300000]
        start = (ana_runs[0] - 500) if ana_runs else 300000
        panels.append((kev, stats, spans, names, pairs, start))
        print(json.dumps(stats))
    json.dump(report, open(os.path.join(out, 'report.json'), 'w'), indent=2)

    fig, axes = plt.subplots(len(panels), 1, figsize=(12, 2.9 * len(panels)), dpi=150)
    if len(panels) == 1:
        axes = [axes]
    for ax, (kev, st, spans, names, pairs, start) in zip(axes, panels):
        label = 'Real-time priority (FIFO 40)' if 'rt' in os.path.basename(kev) else 'Normal priority (10)'
        title = (f"{label}: analyser waited median {st['wait_us_median']:.0f} µs, "
                 f"worst {st['wait_us_max'] / 1000:.2f} ms for a CPU ({st['analyser_wakeups']} wake-ups in 1 s)")
        draw(ax, spans, names, pairs, title, start)
    fig.legend(handles=[Patch(color=c, label=n) for n, c in COLOURS.items()] +
               [Patch(color='#F1EEE6', label='kernel / idle')],
               loc='lower center', ncol=5, frameon=False, fontsize=9)
    fig.suptitle('QNX kernel trace, 40 ms excerpt, 4 busy threads running. Dotted lines: a new ECG sample every 4 ms.\n'
                 'Analyser wait: | sample ready, orange until the analyser runs. Runs shorter than 0.12 ms are drawn 0.12 ms wide.',
                 fontsize=10, x=0.01, ha='left')
    fig.tight_layout(rect=(0, 0.07, 1, 0.95))
    fig.savefig(os.path.join(out, 'timeline.png'))
    print('wrote', os.path.join(out, 'report.json'), os.path.join(out, 'timeline.png'))


if __name__ == '__main__':
    main(sys.argv[1:])
