#!/usr/bin/env bash
# Copies the QNX build, the monitor page and the demo recordings to the target.
#   tools/qnx/deploy.sh [ssh-host]      (default host alias: qnxvm)
set -euo pipefail
HOST=${1:-qnxvm}
cd "$(dirname "$0")/../.."
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
cp build/qnx/{ecg-adc,shockable,telemetry,hog} tools/qnx/run.sh viewer/index.html viewer/experiment.html "$STAGE"/
for rec in cudb_cu01 vfdb_420 vfdb_418; do
    cp "data/prepared/$rec.raw" "$STAGE"/
    db=${rec%%_*}; r=${rec#*_}
    grep "^$db,$r," data/prepared/labels.csv >> "$STAGE/labels.csv"
done
ssh "$HOST" 'mkdir -p /data/shockable'
scp -q "$STAGE"/* "$HOST":/data/shockable/
ssh "$HOST" 'chmod +x /data/shockable/{ecg-adc,shockable,telemetry,hog,run.sh}; ls -l /data/shockable'
