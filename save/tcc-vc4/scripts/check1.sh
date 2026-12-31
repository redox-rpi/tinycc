#!/bin/bash
# check1.sh <tinycc dir> <prog.c>... : vc4-tcc build in resim against host gcc; prints seed result
P=$HOME/rbc-build/toolchains/prefix/bin/vc4-elf-
E=$HOME/rpi-project/tcc-vc4/opt/resim/build/vc4emul/vc4emul
T=$(cd $1 && pwd); shift
N=$(dirname $(dirname $(command -v ${P}gcc || echo ${P}gcc)))/vc4-elf/include
I=/usr/include/csmith; D="-DNO_LONGLONG -DUSE_MATH_MACROS"
w=$(mktemp -d); trap 'rm -rf $w' EXIT
${P}gcc -O1 -fno-jump-tables -c $T/tests/vc4/sim-rt.c -o $w/rt.o
for f; do
  gcc -O0 -w $D -I$I $f -o $w/host && timeout 10 $w/host > $w/h.out
  $T/vc4-tcc -B$T -nostdinc -I$T/include -I$N -I$I $D -w -c $f -o $w/p.o || { echo "$f tcc-error"; continue; }
  (cd $T/tests/vc4 && ${P}gcc -T vc4-sim.ld $w/p.o $w/rt.o -o $w/p.elf) && ${P}objcopy -O binary $w/p.elf $w/mem.bin && truncate -s 16M $w/mem.bin
  timeout 10 $E $w/mem.bin 0 0 > $w/v.out 2>/dev/null; r=$?
  a=$(grep '^checksum' $w/h.out); b=$(grep '^checksum' $w/v.out | tr -d '\r')
  [ "$a" = "$b" ] && echo "$(basename $f) same" || echo "$(basename $f) DIFF rc=$r"
done
