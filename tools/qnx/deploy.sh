#!/usr/bin/env bash
# Copies the QNX build, the monitor page and the demo recordings to the target.
#   tools/qnx/deploy.sh [ssh-host]      (default host alias: qnxvm)
set -euo pipefail
HOST=${1:-qnxvm}
cd "$(dirname "$0")/../.."
: "${QNX_TARGET:?source ~/qnx800/qnxsdp-env.sh first}"
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
cp build/qnx/{ecg-adc,shockable,telemetry,hog} "$QNX_TARGET/x86_64/usr/sbin/slm" tools/qnx/run.sh viewer/index.html viewer/experiment.html viewer/architecture.html viewer/arch-trace.js "$STAGE"/
for rec in cudb_cu01 vfdb_420 vfdb_418; do
    cp "data/prepared/$rec.raw" "$STAGE"/
    db=${rec%%_*}; r=${rec#*_}
    grep "^$db,$r," data/prepared/labels.csv >> "$STAGE/labels.csv"
done
# QNX refuses to overwrite a running executable: stop the system first.
ssh "$HOST" 'mkdir -p /data/shockable; [ -x /data/shockable/run.sh ] && /data/shockable/run.sh stop; true'
scp -q "$STAGE"/* "$HOST":/data/shockable/
ssh "$HOST" 'chmod +x /data/shockable/{ecg-adc,shockable,telemetry,hog,slm,run.sh}; ls -l /data/shockable'
