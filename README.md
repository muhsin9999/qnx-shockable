# Shockable

A real-time shock-advisory engine for an automated external defibrillator (AED), built for QNX 8.0.

> **Not a medical device.** This is a research and demonstration project. It has not been clinically validated and must never be used on people.

## Status
- **Done (host build, Linux):** the engine and the accuracy evaluation on PhysioNet recordings. The engine is portable C99 with no heap use, and it filters, detects beats and classifies rhythm.
- **In progress:** the QNX 8.0 system (resource manager, scheduling, tracing), the monitor display and the documentation.

## Accuracy so far
Measured on patients the model never saw: 5-fold cross-validation grouped by recording over PhysioNet cudb and vfdb, with 8-second decisions. Full numbers are in `results/accuracy.json`.

| Rhythm | Result | AHA performance goal |
|---|---|---|
| Ventricular fibrillation / flutter: shock advised | 88.2% | > 90% (not met) |
| Ventricular tachycardia: shock advised | 79.5% | > 75% (met) |
| Normal sinus rhythm: no shock | 96.5% | > 99% (not met) |
| Other non-shockable rhythms: no shock | 98.6% | > 95% (met) |

Most normal-rhythm false alarms come from a single recording (vfdb 418), whose labelled-normal rhythm is a fast, wide-complex rhythm.

## Build and evaluate (Linux host)
```sh
python3 -m venv .venv && .venv/bin/pip install -r tools/requirements.txt
.venv/bin/python -I tools/fetch_data.py   # download PhysioNet cudb + vfdb
.venv/bin/python -I tools/prep.py         # raw streams + 4 s window labels
make                                      # build/featdump
.venv/bin/python -I tools/train.py        # score; --write regenerates the model
```

## Data
- [Creighton University Ventricular Tachyarrhythmia Database](https://physionet.org/content/cudb/) and [MIT-BIH Malignant Ventricular Ectopy Database](https://physionet.org/content/vfdb/), from PhysioNet (ODC-By 1.0). They are downloaded by the script, not stored in this repository.
- Goldberger et al., "PhysioBank, PhysioToolkit, and PhysioNet", *Circulation* 101(23), 2000.

## Licence
MIT
