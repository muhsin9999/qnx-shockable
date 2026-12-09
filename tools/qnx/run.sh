#!/bin/ksh
# Runs Shockable on the QNX target.
#   run.sh [rt|naive] [demo] [load]
#     rt      analyser at SCHED_FIFO priority 40 (default)
#     naive   analyser at ordinary priority 10, like a normal app
#     demo    vf  = cudb cu01 from 196 s (normal rhythm, then VF: unsynchronised shock)
#             vt  = vfdb 420 from 1492 s (regular VT: synchronised shock)
#     load    hog = four busy threads at ordinary priority 10; none = no load
#   run.sh experiment [demo]
#     two analysers read the same /dev/ecg0 at once: one at ordinary
#     priority 10, one at SCHED_FIFO 40. The load is switched on and off
#     from the experiment page (http://<target>:8080/experiment). Each
#     analyser logs to /tmp/shockable-naive.log and /tmp/shockable-rt.log.
#   run.sh slm [demo]
#     the RT system launched and supervised by QNX SLM (System Launch and
#     Monitor): any process that dies is restarted. Try: slay -s SEGV shockable
# Stop everything with: run.sh stop
cd /data/shockable || exit 1
function stop_all { for p in slm shockable ecg-adc telemetry hog; do slay -Q $p >/dev/null 2>&1; done; sleep 1; }
[ "$1" = stop ] && { stop_all; exit 0; }
MODE=${1:-rt}; DEMO=${2:-vf}; LOAD=${3:-none}
case $DEMO in
  vf) REC=cudb_cu01; START=196 ;;
  vt) REC=vfdb_420; START=1492 ;;
  *)  echo "unknown demo $DEMO"; exit 2 ;;
esac
stop_all
if [ "$MODE" = slm ]; then
  CFG=/tmp/shockable-slm.xml
  cat > $CFG <<EOF
<SLM:system>
  <SLM:component name="telemetry">
    <SLM:command>/data/shockable/telemetry</SLM:command>
    <SLM:args>-w /data/shockable/index.html</SLM:args>
    <SLM:repair>restart</SLM:repair>
  </SLM:component>
  <SLM:component name="ecg-adc">
    <SLM:command>/data/shockable/ecg-adc</SLM:command>
    <SLM:args>-r /data/shockable/$REC.raw -s $START -l</SLM:args>
    <SLM:waitfor wait="pathname">/dev/ecg0</SLM:waitfor>
    <SLM:repair>restart</SLM:repair>
  </SLM:component>
  <SLM:component name="shockable">
    <SLM:depend>ecg-adc</SLM:depend>
    <SLM:command>/data/shockable/shockable</SLM:command>
    <SLM:args>-p 40 -s $START -t /data/shockable/labels.csv -r $REC -L "supervised by SLM"</SLM:args>
    <SLM:repair>restart</SLM:repair>
  </SLM:component>
</SLM:system>
EOF
  exec ./slm -V $CFG
fi
if [ "$MODE" = experiment ]; then
  ./telemetry -w /data/shockable/index.html -H /data/shockable/hog \
      -R /shockable-tel-naive:naive -R /shockable-tel-rt:rt &
  ./ecg-adc -r $REC.raw -s $START -l &
  waitfor /dev/ecg0 5
  # Each analyser keeps its own log, so their summaries don't interleave.
  ./shockable -n -s $START -t labels.csv -r $REC -T /shockable-tel-naive 2>/tmp/shockable-naive.log &
  exec ./shockable -p 40 -s $START -t labels.csv -r $REC -T /shockable-tel-rt 2>/tmp/shockable-rt.log
fi
./telemetry -w /data/shockable/index.html &
./ecg-adc -r $REC.raw -s $START -l &
waitfor /dev/ecg0 5
LTXT=""
if [ "$LOAD" = hog ]; then ./hog -t 4 & LTXT="4 busy threads at priority 10"; else LTXT="no background load"; fi
if [ "$MODE" = naive ]; then
  exec ./shockable -n -s $START -t labels.csv -r $REC -L "$LTXT"
else
  exec ./shockable -p 40 -s $START -t labels.csv -r $REC -L "$LTXT"
fi
