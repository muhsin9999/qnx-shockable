#!/usr/bin/env bash
# Builds the public copy of the architecture page (the one hosted on Vercel).
# It is the same page the QNX target serves at /architecture, plus captures of
# the monitor and experiment pages, which need a QNX target to run live.
#   tools/build_site.sh            -> build/shockable-architecture/
#   cd build/shockable-architecture && vercel deploy --prod
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=build/shockable-architecture
mkdir -p "$OUT"
cp viewer/architecture.html "$OUT/index.html"
cp viewer/arch-trace.js "$OUT/"
cp docs/img/monitor.png docs/img/experiment.png "$OUT/"
echo "built $OUT:"; ls -l "$OUT"
