#!/bin/bash
# lb-run.sh: time every loop of loopbench (linked into this folder's
# monitor build, in L2 like the monitor's own code) at every even offset
# in a 32-byte block (tinycc #40). Run it with that monitor open (after
# rbc-load.sh --enter <its .bin> c1000000 chainmon).
# Output (stdout): one line per run "kind offset rep us"; a summary table
# at the end. Same TTY/LOG conventions as rbc-load.sh (one serial reader).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
TTY="${TTY:-$(python3 ~/pitest-tools/serdev.py)}"
LOG="${LOG:-$HOME/redox-rpi/logs/serial.log}"
LB="${LB:-8000d7c0}"   # nm: loopbench in this folder's monitor build
REPS="${REPS:-2}"

log_size() { stat -c %s "$LOG"; }
wait_ret() {
	local off=$1 line
	for ((i = 0; i < 150; i++)); do
		line=$(tail -c +$((off + 1)) "$LOG" | tr -d "\r" | grep -a -m1 -E "^(ok ret|err)" || true)
		if [ -n "$line" ]; then echo "$line"; return 0; fi
		sleep 0.2
	done
	echo "timeout" >&2; return 1
}
# name kind n addr
CASES="alu6 0 10000000 0
alu18 1 10000000 0
alu30 2 10000000 0
crc32-cached 3 1048576 82000000
crc32-uncached 3 1048576 c2000000
memset 4 16777216 88000000"
out=$(mktemp)
for rep in $(seq 1 "$REPS"); do
	while read -r name kind n addr; do
		for off in $(seq 0 2 30); do
			sleep 0.1
			o=$(log_size)
			printf "g %s %x %x %x %s\r" "$LB" "$kind" "$off" "$n" "$addr" > "$TTY"
			r=$(wait_ret "$o")
			case "$r" in "ok ret "*) us=$((16#${r#ok ret })) ;; *) echo "$name $off: $r" >&2; exit 1 ;; esac
			echo "$name $off $rep $us" | tee -a "$out"
		done
	done <<< "$CASES"
done
python3 -I - "$out" <<"PY"
import sys, collections
t = collections.defaultdict(list)
for l in open(sys.argv[1]):
    name, off, rep, us = l.split()
    t[name, int(off)].append(int(us))
names = list(dict.fromkeys(k[0] for k in t))
print("offset " + " ".join("%14s" % n for n in names))
for off in range(0, 32, 2):
    print("  0x%02x " % off + " ".join("%14s" % "/".join(str(v) for v in t[n, off]) for n in names))
PY
rm -f "$out"
