#!/bin/bash
# Boot check in the simulator (SPDX-License-Identifier: LGPL-2.1-or-later):
# rpi-open-firmware's bootcode built by vc4-elf-gcc and with vc4-tcc
# objects must print the same on the UART when both boot in resim.
#
#   tests/vc4/boot-sim.sh <rpi-open-firmware checkout> <vc4-prefix> <vc4emul>
#
# 1. The monitor build (MONITOR=1) with the GPU monitor's files from vc4-tcc
#    (rof #66: v3d/v3dpc in monitor.c and power.c, HDMI and the boot screen;
#    the whole build from vc4-tcc leaves less than 12 KB of stack). The
#    monitor gets the commands in CMDS on its UART and runs each.
# 2. The release build (MONITOR=0), every file from vc4-tcc, up to its
#    "M1 done" line.
#
#   TCC_FILES="..."   the files of check 1 (default: the GPU monitor set)
#   CMDS="..."        the monitor commands of check 1, one per line
#   KEEP=dir          keep the images and the UART outputs there
#
# resim has no model of the SoC's clocks, SDRAM controller, V3D or HVS.
# boot-sim.mmio gives the registers whose value the boot needs (SDRAM mode
# registers: 128 MB, as much RAM as resim has), every other register reads
# 0, then all ones, then 0, ... (VC4EMUL_MMIO=toggle), so that each wait
# for a status bit ends. The outputs are those of no real chip; what counts
# is that both compilers' code does the same with them. Needs a resim with
# VC4EMUL_MMIO, VC4EMUL_STDIN, VC4EMUL_L2 and VC4EMUL_MAX (pins.sh).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
fw=$(cd "$1" && pwd)
prefix=$2
emul=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
out=${KEEP:-$(mktemp -d)}
mkdir -p "$out"
[ -n "${KEEP:-}" ] || trap 'rm -rf "$out"' EXIT
gpumon="monitor diag power hvs hdmi bootscreen thermal mbox"
# (the default runs through on GCC's image; other orders can reach code
# that takes a toggled register value as an address)
cmds=${CMDS:-$'v3d\nv3dpc 0 100\nregs\nhdmistat\nbs\ntemp'}

# run <image> <output> [stdin]: boot in resim, UART output to <output>;
# the version in the first line differs between the builds (BUILD_ID)
run() {
	VC4EMUL_L2=1 VC4EMUL_MMIO=toggle VC4EMUL_MMIO_FIXED="$here/boot-sim.mmio" \
		VC4EMUL_STDIN=${3:+1} VC4EMUL_MAX=${max:-0} \
		"$emul" "$1" 0x80000000 0x80000000 2>"$2.err" <<< "${3:-}" |
		sed '1,3s/^redox-rpi bootcode [^ ]*/redox-rpi bootcode VERSION/' > "$2" || true
	cat "$2.err" >&2
}

# 1. monitor build, GPU monitor files from vc4-tcc
TCC_FILES=${TCC_FILES:-$gpumon} GCC_O2=0 KEEP="$out/monitor" \
	"$here/bootcode-build.sh" "$fw" "$prefix" | tail -2
# an empty line first: the monitor waits for Enter
max=200000000
run "$out/monitor/bootcode-gcc-Os.bin" "$out/monitor-gcc.txt" $'\n'"$cmds"
run "$out/monitor/bootcode-tcc.bin" "$out/monitor-tcc.txt" $'\n'"$cmds"
grep -q 'VC4EMUL_STDIN: end of input' "$out/monitor-gcc.txt.err" ||
	{ echo "monitor (GCC) did not read all commands" >&2; exit 1; }
grep -q 'VC4EMUL_STDIN: end of input' "$out/monitor-tcc.txt.err" ||
	{ echo "monitor (TCC) did not read all commands" >&2; exit 1; }
n=$(grep -c '^ok ' "$out/monitor-gcc.txt" || true)
diff -u "$out/monitor-gcc.txt" "$out/monitor-tcc.txt" >&2 ||
	{ echo "monitor build: TCC objects print other lines than GCC's" >&2; exit 1; }
echo "monitor build ($(echo $gpumon | wc -w) files from vc4-tcc): same $(wc -l < "$out/monitor-gcc.txt") lines as GCC, $n ok lines"

# 2. release build, every file from vc4-tcc, up to "M1 done"
MONITOR=0 GCC_O2=0 KEEP="$out/release" "$here/bootcode-build.sh" "$fw" "$prefix" | tail -2
max=20000000
for c in gcc tcc; do
	img=$out/release/bootcode-$c.bin
	[ $c = tcc ] || img=$out/release/bootcode-gcc-Os.bin
	run "$img" "$out/release-$c.full"
	sed '/^M1 done/q' "$out/release-$c.full" > "$out/release-$c.txt"
	grep -q '^M1 done' "$out/release-$c.txt" ||
		{ echo "release build ($c): no M1 done line" >&2; exit 1; }
done
diff -u "$out/release-gcc.txt" "$out/release-tcc.txt" >&2 ||
	{ echo "release build: vc4-tcc prints other lines than GCC" >&2; exit 1; }
echo "release build (all from vc4-tcc): same $(wc -l < "$out/release-gcc.txt") lines as GCC up to M1 done"
