"""Download the two PhysioNet databases used for training and testing.

  cudb - Creighton University Ventricular Tachyarrhythmia Database (35 records)
  vfdb - MIT-BIH Malignant Ventricular Ectopy Database (22 records)

Both are published under the Open Data Commons Attribution License v1.0.
Usage: python -I tools/fetch_data.py   (then tools/prep.py)
"""
import os
import wfdb

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'data')
for db in ('cudb', 'vfdb'):
    wfdb.dl_database(db, dl_dir=os.path.join(ROOT, db))
    print(db, 'downloaded')
