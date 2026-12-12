#!/bin/bash
# Whole session benchmark: Xplora DE vs IceWM + Xorg, fresh container per run,
# median of RUNS. Appends medians to bench/results.tsv with NOTE.
# Usage: RUNS=3 IDLE=60 NOTE="..." STEP=1.2 bench/run.sh
set -eu
cd "$(dirname "$0")/.."
RUNS=${RUNS:-3}; IDLE=${IDLE:-60}; STEP=${STEP:-?}; NOTE=${NOTE:-}
exec 9>/tmp/xde-bench.lock; flock -n 9 || { echo "another bench is running"; exit 1; }
tests/dev.sh 'ninja -C build >/dev/null'
raw=$(mktemp)
for s in xde icewm; do for r in $(seq $RUNS); do
  podman run --rm --network=none --userns=keep-id -v "$PWD":/proj:Z -e HOME=/tmp -e IDLE=$IDLE \
    localhost/xplora-de-dev bash /proj/bench/in.sh $s | tee -a $raw
done; done
python3 - "$raw" "$STEP" "$NOTE" <<'PY'
import sys,statistics as st,datetime
rows=[l.rstrip('\n').split('\t') for l in open(sys.argv[1]) if l.strip()]
out=open('bench/results.tsv','a')
for s in ('xde','icewm'):
    r=[x for x in rows if x[0]==s]
    med=lambda i: int(st.median(int(x[i]) for x in r))
    line=[datetime.date.today().isoformat(),sys.argv[2],s,med(1),med(2),med(3),med(4),med(5),f"{sys.argv[3]} procs={r[0][6]} runs={len(r)}"]
    print('\t'.join(map(str,line))); out.write('\t'.join(map(str,line))+'\n')
PY
