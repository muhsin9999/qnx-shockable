# Shockable

A real-time shock-advisory system for an automated external defibrillator (AED), built for QNX 8.0.
It reads a heart rhythm one sample at a time, decides within seconds whether a shock is advised,
and runs the AED protocol: charge, shock (synchronised to the heartbeat when it can be), then CPR.

> **Not a medical device.** This is a research and demonstration project. It runs on recorded
> ECG data from PhysioNet, the "shock" is a simulated event, and it must never be used on people.

![The Shockable monitor running on QNX 8.0: ventricular fibrillation detected, shock advised, capacitor charging](docs/img/monitor.png)

*The monitor during a live run on QNX 8.0 (PhysioNet cudb cu01). The rhythm changes from normal to
ventricular fibrillation, the analyser advises a shock and the simulated capacitor charges. The bottom
band is the timing record for this run, and the right-hand column shows the QNX priority of each process.*

**Category:** Robotics & Medical. **Target:** QNX SDP 8.0 on QEMU x86_64. **Toolchain:** `qcc` (GCC 12.2, `gcc_ntox86_64`).

**Interactive architecture:** [shockable-architecture.vercel.app](https://shockable-architecture.vercel.app). Explore the processes,
replay a sample's journey, and scroll through the real QNX kernel trace in your browser, with no QNX needed.

**What it shows, in one table.** The same heart (PhysioNet vfdb 420, ventricular tachycardia), the same code, the same
CPU load (four busy threads), for 5 minutes. Only the scheduling priority differs. [Log](results/2026-12-09-experiment-vt-load.log).

| | Normal priority | **Real-time on QNX** |
|---|---|---|
| Samples analysed late (4 ms deadline) | 75,699 of 76,989 | **3** of 76,989 (worst 6.2 ms) |
| Heartbeats where a synchronised shock would fire (QRS onsets), handled more than 60 ms late | **6 of 451** (worst: 815 ms) | **0** of 451 (worst: 0.3 ms) |
| Shock decisions | 10 | 10 (identical) |

A synchronised shock has to land on the heartbeat: the standard allows 60 ms after the R wave (IEC 60601-2-4),
because a shock that lands later, on the T wave, can itself start ventricular fibrillation. At normal priority the
analyser reaches the right decision, just too late: about 1 synchronised shock in 75 would have arrived off the beat,
some of them nearly a whole heartbeat late. (The VM itself stalled for up to 2.6 s during this run, which is the
likely cause of the real-time lane's 3 late samples; an earlier run, on the build before the fix described under
"Found in review", missed none: [log](results/2026-12-09-experiment-vt-load-before-fix.log).) Most ECG projects measure how fast the software is; this one measures
whether the shock lands where the patient needs it.

---

## The problem

When someone's heart stops, the first shock is the one that matters. An AED has to look at the
heart rhythm and decide, on its own, whether to shock. Shocking a normal heart can stop it, and
not shocking ventricular fibrillation (VF) leaves the person to die. The American Heart Association
sets performance goals for this decision (Kerber et al., *Circulation*, 1997).

The decision is also a timing problem:

- **Every sample has a deadline.** The ECG arrives at 250 samples per second, so each sample must be
  filtered and analysed within 4 ms, before the next one arrives. A late analyser falls behind the heart.
- **Some shocks must land on the beat.** For organised rhythms such as ventricular tachycardia (VT),
  the shock must be synchronised to the R wave. A shock on the T wave can itself cause VF. The device
  standard (IEC 60601-2-4) allows 60 ms from the R wave.
- **The device cannot freeze.** If a component fails mid-rescue, it has to come back on its own.

On a general-purpose system, the analyser competes with everything else on the CPU: the display, logging,
networking. QNX is built for this. It is a real-time microkernel with priority scheduling, isolated
processes and supervised restarts, and BlackBerry QNX has long offered an OS for medical devices
assessed against IEC 62304. Shockable shows those properties doing real work in an AED.

## What it does

- **Reads the heart through a QNX driver.** `ecg-adc` is a resource manager that publishes `/dev/ecg0`
  and delivers a sample every 4 ms, like an analogue-to-digital converter would.
- **Analyses every sample in real time.** `shockable` filters the signal (1–30 Hz), detects heartbeats
  (a Pan-Tompkins style detector), computes 12 rhythm features every 4 seconds and classifies the rhythm
  with a 200-tree gradient-boosted model compiled into C. Portable C99, no heap allocation.
- **Keeps the AI on a leash.** The machine-learning model runs inside the real-time analyser with a
  fixed cost (no allocation, no I/O; about 21 µs per sample on average, including the filter and detector),
  and it never fires anything itself: its advice becomes a shock only through the AED state machine,
  which waits for a confirmed decision, charges, and aborts if the rhythm changes. The model is fast to
  replace; the safety logic and the timing guarantees around it are not.
- **Runs the AED protocol.** Analyse → charge (5 s) → ready → shock → CPR, or no shock → CPR. If the
  rhythm changes while charging, the charge is aborted.
- **Synchronises the shock when the rhythm is organised.** If the last five QRS onsets are regular, the
  shock fires on the next QRS onset; otherwise (VF) it fires straight away.
- **Survives a crash.** Under QNX SLM (System Launch and Monitor), a killed analyser is restarted and back
  on the live ECG stream in about 200 ms.
- **Shows it all on a monitor.** A browser screen styled on a real monitor-defibrillator: the
  message bar, a 16-second ECG sweep, heart rate, the decision, the true label from the recording, and
  a live timing record. It is served by a low-priority process that the analyser never waits for.
- **Proves why QNX matters.** An experiment page runs two copies of the analyser on the same heart at
  the same time, one at normal priority and one at real-time priority, and lets you switch on a
  CPU-hogging background load.

## Why QNX: the same heart, two priorities

![Experiment page: with background load on, the normal-priority analyser missed 35,252 of 36,000 deadlines and 3 of 206 synchronised shocks would have landed off the beat; the real-time one missed 1 deadline and 0 shocks](docs/img/experiment.png)

Both analysers read the same `/dev/ecg0` stream with the same code on the same CPUs. Only the scheduling
priority differs. The load is four busy threads at ordinary priority 10.

**Measured on QNX 8.0 (QEMU, 2 vCPUs), both at once for 5 minutes, with the load on throughout**
([log](results/2026-12-09-experiment-vt-load.log); an earlier 70 s run gave 17,763 of 17,772 and 0 of 17,760):

| Analyser | Deadlines missed (4 ms) | Mean time per sample | Worst |
|---|---|---|---|
| Normal priority (`SCHED_OTHER`, 10) | 75,699 of 76,989 | 18 ms | 1.1 s |
| Real-time priority (`SCHED_FIFO`, 40) | **3 of 76,989** | **22 µs** | 6.2 ms |

Time is measured from the moment the driver acquired a sample to the moment the decision for it was
finished. In the screenshot above (VT recording, load on), the real-time lane missed one deadline: 4.49 ms against the
4 ms limit. A headless browser was capturing the page on the same host machine at the time, which is the likely
cause; the 5-minute logged run above, with no browser capturing, missed none.

**The kernel trace shows why.** QNX's `tracelogger` recorded one second of scheduler events under load,
and `tools/trace_report.py` measures how long the analyser waited for a CPU each time a sample arrived:

| Analyser | Wake-ups | Median wait | 99th percentile | Worst | Waits over 4 ms |
|---|---|---|---|---|---|
| Real-time (FIFO 40) | 243 | 2.5 µs | 26 µs | 0.33 ms | 0 |
| Normal (10) | 130 | 7.3 ms | 14.4 ms | 16 ms | 130 (all) |

![QNX kernel trace, 40 ms excerpt: the real-time analyser runs within microseconds of each sample; the normal one waits behind the load](results/trace/timeline.png)

The normal-priority analyser woke only 130 times in a second that delivered 250 samples. It was so far
behind that each wake-up drained a backlog.

## Architecture

[![The interactive architecture page: processes placed by QNX priority, the path one heartbeat sample takes, and what was measured](docs/img/architecture.png)](https://shockable-architecture.vercel.app)

*[Open the interactive version](https://shockable-architecture.vercel.app). It has four tabs:*
- *Map: click any process to see what it does and what was measured.*
- *Journeys: replays one sample, a shock decision and a crash, step by step.*
- *Kernel trace: scroll through the whole recorded second of scheduler events.*
- *Decisions: why each design choice was made.*

*The same page is served by the QNX target at `/architecture`.*

```
            QNX 8.0 microkernel (procnto); priorities shown
 ┌──────────────────────┐   read() on /dev/ecg0    ┌──────────────────────────┐
 │ ecg-adc     FIFO 50  │ ───────────────────────▶ │ shockable       FIFO 40  │
 │ resource manager     │   QNX message passing:   │ engine + AED advisor     │
 │ timer pulse / 4 ms   │   reply when sample due  │ deadline check / sample  │
 └──────────────────────┘                          └────────────┬─────────────┘
                                                                │ shared-memory ring
                                                                │ (never blocks the analyser)
 ┌──────────────────────┐                          ┌────────────▼─────────────┐
 │ slm                  │  restarts any process    │ telemetry         RR 12  │──▶ browser
 │ launch + supervise   │  that dies               │ HTTP + Server-Sent Events│    monitor
 └──────────────────────┘                          └──────────────────────────┘
```

- **The ECG path uses QNX message passing.** The analyser blocks in `read()`. The driver does not
  reply until a sample is acquired, then replies straight away, so the analyser runs the moment its data
  exists, at its own priority. No polling, no sleeping.
- **The display path is one-way.** The analyser writes display events into a shared-memory ring and
  never waits. If the telemetry process is slow, starved or dead, it only loses display frames; the
  analyser cannot be held up by it.
- **Priorities follow the job.** Driver 50, analyser 40, display 12, background work 10.

## Where the QNX-specific code is

| What | Where |
|---|---|
| Resource manager publishing `/dev/ecg0`: `resmgr_attach`, `iofunc_*`, dispatch loop | [`src/qnx/ecg-adc.c`](src/qnx/ecg-adc.c), `main()` |
| Blocking read answered later: `_RESMGR_NOREPLY`, then `MsgReply` when the sample is due | `io_read()`, `reply_samples()` in `src/qnx/ecg-adc.c` |
| Unblocking a parked reader on signal or timeout | `io_unblock()` in `src/qnx/ecg-adc.c` |
| 4 ms acquisition clock: `timer_create` with a `SIGEV_PULSE`, handled by `pulse_attach` | `on_tick()` and `main()` in `src/qnx/ecg-adc.c` |
| Driver channel with `_NTO_CHF_FIXED_PRIORITY`, so serving a low-priority reader can't lower it | `main()` in `src/qnx/ecg-adc.c` |
| Real-time scheduling: `SCHED_FIFO` driver and analyser (memory locked with `mlockall`), `SCHED_RR` display | `src/qnx/ecg-adc.c`, [`src/qnx/shockable.c`](src/qnx/shockable.c), `src/qnx/telemetry.c` |
| Per-sample deadline measurement (`CLOCK_MONOTONIC`, acquisition → decision) | `main()` loop in `src/qnx/shockable.c` |
| Shared-memory telemetry ring (`shm_open`, single writer, sequence numbers) | [`src/qnx/ipc.h`](src/qnx/ipc.h), `src/qnx/shockable.c`, `src/qnx/telemetry.c` |
| Supervision and restart with QNX SLM | `run.sh slm` in [`tools/qnx/run.sh`](tools/qnx/run.sh) |
| Background load for the experiment (`posix_spawn`, busy threads) | `src/qnx/hog.c`, `/api/load` in `src/qnx/telemetry.c` |
| Kernel trace capture (`tracelogger`) and analysis (`traceprinter`) | [`results/trace/`](results/trace), [`tools/trace_report.py`](tools/trace_report.py), [`tools/trace_export.py`](tools/trace_export.py) |
| QNX build | `make qnx` in [`Makefile`](Makefile) |
| QNX image customisation (adds `sshd-auth`) | [`tools/qnx/vm/ifs_files.custom`](tools/qnx/vm/ifs_files.custom) |

## Results

**Timing on QNX** (above): 3 of 76,989 deadlines missed at real-time priority under load (during VM
stalls), against 75,699 of 76,989 at normal priority. Heartbeats where a synchronised shock would have been
handled more than 60 ms late: 0 of 451 against 6 of 451.

**Found in review: the driver must not inherit its reader's priority.** A QNX server thread normally runs at
the priority of the client whose message it is handling. `ecg-adc` serves both analysers, so a read from the
normal-priority one dropped it to priority 10, where the busy threads could delay the next 4 ms tick for both.
It now creates its channel with `_NTO_CHF_FIXED_PRIORITY` and stays at 50 (`pidin` output is in the log).

**Crash recovery under SLM:** after `slay -s SEGV shockable`, SLM restarted the analyser and it was back
on the live stream about 200 ms later (50 samples unanalysed, measured on two crashes; an earlier run
measured about 130 ms). No deadline was missed once it was back. [Log](results/2026-12-09-slm-restart.log). The
monitor shows a restart notice. The digital filter is primed on its first sample, so a restart does not
produce a burst of false readings.

**Synchronised shock:** [sync accuracy log](results/2026-12-09-sync-latency.log). In the VT demo (PhysioNet vfdb 420), the device delivered two synchronised
shocks, then fell back to an immediate shock when the rhythm stopped being regular. Measured over
15,833 annotated beats in the Creighton database, the fast QRS trigger fired for 95.3% of beats, and
99.6% of those triggers came within 60 ms of the R wave (median 12 ms *before* the R peak, because
it fires on the QRS onset). It also fired 2,212 times away from any beat, which is why a shock is only
synchronised when five triggers in a row are regular.

**Rhythm accuracy:** measured on patients the model never saw (5-fold cross-validation grouped by
recording, over PhysioNet cudb and vfdb, 8-second decisions). Full numbers are in
[`results/accuracy.json`](results/accuracy.json).

| Rhythm | Correct decision | AHA performance goal |
|---|---|---|
| Ventricular fibrillation / flutter: shock | 88.0% | > 90% (not met) |
| Ventricular tachycardia: shock | 79.4% | > 75% (met) |
| Normal sinus rhythm: no shock | 96.5% | > 99% (not met) |
| Other non-shockable rhythms: no shock | 98.5% | > 95% (met) |

Most normal-rhythm false alarms come from one recording (vfdb 418), whose labelled-normal rhythm is a
fast, wide-complex rhythm. The model used in the demos is trained on all records, so the demo
recordings were part of its training data.

## Build and run on QNX 8.0

You need a Linux host (or WSL2) with QNX SDP 8.0 installed. A free non-commercial licence is
available from [qnx.com](https://www.qnx.com/getqnx).

**1. Build a QEMU target image** (once):

```sh
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnxvm/local/snippets && cd ~/qnxvm
cp /path/to/qnx-shockable/tools/qnx/vm/ifs_files.custom local/snippets/   # adds sshd-auth for ssh
mkqnximage --type=qemu --arch=x86_64 --cpu=2 --ram=1G --hostname=shockable \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub --run
```

Note the target's IP address when it boots, and add it to `~/.ssh/config` as host `qnxvm` with user
`root`.

**2. Build, copy and run:**

```sh
# on the host
source ~/qnx800/qnxsdp-env.sh
make qnx                      # build/qnx/{ecg-adc,shockable,telemetry,hog}
tools/qnx/deploy.sh qnxvm     # binaries, SLM, run.sh, monitor pages and demo recordings -> /data/shockable
ssh -f -N -L 8080:localhost:8080 qnxvm     # forward the monitor to the host

# on the target
/data/shockable/run.sh rt vf          # real-time analyser, VF demo   -> http://localhost:8080
/data/shockable/run.sh rt vt          # VT demo with synchronised shocks
/data/shockable/run.sh rt vf hog      # with four busy threads running
/data/shockable/run.sh naive vf hog   # the same at normal priority, for comparison
/data/shockable/run.sh experiment vf  # both analysers side by side -> http://localhost:8080/experiment
/data/shockable/run.sh slm vf         # supervised by SLM; then try: slay -s SEGV shockable
/data/shockable/run.sh stop
```

`deploy.sh` copies the prepared recordings, so run the data steps in the next section first.

**3. Kernel trace (optional):**

```sh
# on the target, with a run going
tracelogger -w -n 0 -s 1 -f /tmp/rt-load.kev
# on the host (traceprinter comes from the SDP environment)
source ~/qnx800/qnxsdp-env.sh
scp qnxvm:/tmp/rt-load.kev results/trace/
python3 -I tools/trace_report.py results/trace/rt-load.kev results/trace/naive-load.kev
.venv/bin/python -I tools/trace_export.py    # refresh the data behind the architecture page
```

## Build and evaluate on a Linux host

The engine is plain C99, so model training, the accuracy evaluation and the tests run on the host.

```sh
python3 -m venv .venv && .venv/bin/pip install -r tools/requirements.txt
.venv/bin/python -I tools/fetch_data.py   # download PhysioNet cudb + vfdb
.venv/bin/python -I tools/prep.py         # raw 250 Hz streams + 4 s window labels
make                                      # host tools: featdump, replay
make check                                # advisor state-machine tests
.venv/bin/python -I tools/train.py        # accuracy; --write regenerates src/engine/shock_model.h
.venv/bin/python -I tools/sync_latency.py # synchronisation trigger vs annotated R waves
```

`build/replay` runs the same engine on Linux and serves the same monitor. It has no real-time
guarantees, and the monitor says so.

## Limitations

- **Not tested on real hardware.** All QNX figures come from QEMU with KVM, inside WSL2, inside
  Hyper-V. In that nested setup the simulated ADC timer itself sometimes fires late (a few
  milliseconds normally, far more at the worst moments). The analyser measures this separately as timer
  lateness, the monitor reports it, and it is not counted against the analyser. On real hardware the
  ADC would raise an interrupt instead.
- **Accuracy is below two AHA goals** (VF and normal rhythm), on two public databases. A real device
  would need far more data and clinical validation.
- **One ECG lead, recorded data only.** There is no real electrode input, impedance check or energy
  delivery.

## Repository layout

```
src/engine/      portable C99 engine: filter, beat detector, features, model, AED advisor
src/qnx/         QNX processes: ecg-adc (resource manager), shockable, telemetry, hog
src/telemetry/   small HTTP + Server-Sent Events server
viewer/          monitor, experiment and architecture pages (arch-trace.js: the kernel traces, exported)
tools/           data download and prep, training, sync and trace analysis, QNX deploy and run scripts
tests/           advisor state-machine tests
results/         accuracy figures and kernel traces
docs/img/        screenshots
```

## Data and references

- [Creighton University Ventricular Tachyarrhythmia Database](https://physionet.org/content/cudb/) and
  [MIT-BIH Malignant Ventricular Ectopy Database](https://physionet.org/content/vfdb/), from PhysioNet
  (ODC-By 1.0). They are downloaded by the script, not stored in this repository.
- Goldberger et al., "PhysioBank, PhysioToolkit, and PhysioNet", *Circulation* 101(23), 2000.
- Kerber et al., "Automatic external defibrillators for public access defibrillation: recommendations for
  specifying and reporting arrhythmia analysis algorithm performance", *Circulation* 95(6), 1997.

## Licence

MIT. See [LICENSE](LICENSE).
