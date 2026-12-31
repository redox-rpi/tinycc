#!/bin/bash
# Speed and code generation test (SPDX-License-Identifier: LGPL-2.1-or-later):
# the firmware boot screen (rpi-open-firmware bootcode/bootscreen.c, #44)
# built by vc4-tcc and by vc4-elf-gcc -Os, run in the resim simulator with
# the firmware own harness (bootcode/tests/bootscreen-sim-main.c, hvs.c
# and printf.c by GCC). Both must print the same RESULT and PLANE lines.
#
#   tests/vc4/bs-sim.sh <rpi-open-firmware checkout> <vc4-prefix> <vc4emul>
#
# BENCH=1 also prints the instructions each build needs (VC4EMUL_COUNT).
# On the Pi 3B+ (Test 1324) bs drew in 93 ms from vc4-tcc against 23 ms
# from GCC -Os before tinycc#44. KEEP=dir keeps the files there.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tcc_dir=$(cd "$here/../.." && pwd)
fw=$(cd "$1" && pwd)
bc=$fw/bootcode
prefix=$2
emul=$3
newlib=$(dirname "$(dirname "$(command -v "${prefix}gcc")")")/vc4-elf/include
if [ -n "${KEEP:-}" ]; then t=$KEEP; mkdir -p "$t"; rm -rf "${t:?}"/*
else t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; fi
[ -f "$bc/tests/bootscreen-sim-main.c" ] || { echo "bs-sim: no bootcode/tests/bootscreen-sim-main.c in $fw"; exit 1; }

defs=(-D__VIDEOCORE4__ -DMONITOR=0 -DHDMI=1)
cflags=(-std=c11 -Os -ffreestanding -fno-builtin -fno-jump-tables -w "${defs[@]}"
	-I"$bc" -isystem "$fw" -isystem "$fw/vc4_include")
for f in "$bc/tests/bootscreen-sim-main.c" "$bc/hvs.c" "$bc/printf.c" "$bc/bootscreen.c"; do
	"${prefix}gcc" "${cflags[@]}" -c "$f" -o "$t/$(basename "$f" .c).o"
done
mv "$t/bootscreen.o" "$t/bs-gcc.o"
"$tcc_dir/vc4-tcc" ${TCCFLAGS-} -B"$tcc_dir" -nostdinc -I"$tcc_dir/include" -I"$newlib" "${defs[@]}" \
	-I"$bc" -I"$fw" -I"$fw/vc4_include" -c "$bc/bootscreen.c" -o "$t/bs-tcc.o"
fail=0
for c in gcc tcc; do
	"${prefix}gcc" -T vc4-sim.ld "$t/bootscreen-sim-main.o" "$t/hvs.o" \
		"$t/printf.o" "$t/bs-$c.o" -o "$t/sim-$c.elf"
	"${prefix}objcopy" -O binary "$t/sim-$c.elf" "$t/sim-$c.bin"
	VC4EMUL_COUNT=1 timeout 600 "$emul" "$t/sim-$c.bin" 0 0 > "$t/out-$c" 2> "$t/err-$c" || true
	grep -E "^(RESULT|PLANE)" "$t/out-$c" > "$t/res-$c" || true
	grep -q "bootscreen-sim: end" "$t/out-$c" || { echo "bs $c did not reach the end"; fail=1; }
	[ -n "${BENCH:-}" ] && echo "bench bs $c: $(grep -o "insns: [0-9]*" "$t/err-$c" || echo "insns: n/a")"
done
if [ $fail = 0 ] && diff -u "$t/res-gcc" "$t/res-tcc" > "$t/diff"; then
	echo "bs tcc ok (same $(wc -l < "$t/res-gcc") lines as GCC)"
else
	echo "bs tcc FAIL"; cat "$t/diff" 2>/dev/null || true; fail=1
fi
exit $fail
