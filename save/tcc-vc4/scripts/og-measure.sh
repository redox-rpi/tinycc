#!/bin/bash
# usage: og-measure.sh label  (env XDUP / XNOPLACE / TCCFLAGS passed through)
set -u
cd ~/rpi-project/tcc-vc4/opt/og
P=$HOME/rbc-build/toolchains/prefix/bin/vc4-elf-
E=$HOME/rpi-project/tcc-vc4/resim-current/vc4emul
o=$HOME/rpi-project/tcc-vc4/opt/og-m/$1; mkdir -p "$o"
LINK=tcc GCC_O2=${GCC_O2:-0} KEEP=$o/sz tests/vc4/bootcode-build.sh ../rof-fb "$P" > $o/size.log 2>&1
BENCH=1 tests/vc4/bs-sim.sh ../rof-gm "$P" "$E" > $o/bs.log 2>&1
BENCH=1 tests/vc4/fat-sim.sh ../rof-fat "$P" "$E" > $o/fat.log 2>&1
BENCH=1 tests/vc4/fb-sim.sh ../rof-fb "$P" "$E" > $o/fb.log 2>&1
printf '%-12s text %s  bin %s  bs %s  fat %s  fb %s\n' "$1" \
  "$(awk '$1=="total"{print $3}' $o/size.log)" \
  "$(grep -o 'with TCC objects [0-9]*' $o/size.log | awk '{print $4}')" \
  "$(grep -o 'bench bs tcc: insns: [0-9]*' $o/bs.log | awk '{print $5}')$(grep -q 'bs tcc ok' $o/bs.log || echo FAIL)" \
  "$(grep -i 'tcc' $o/fat.log | grep -o '[0-9]\{6,\}' | head -1)$(grep -qi fail $o/fat.log && echo FAIL)" \
  "$(grep -i 'tcc' $o/fb.log | grep -o '[0-9]\{6,\}' | head -2 | tr '\n' /)$(grep -qi fail $o/fb.log && echo FAIL)"
