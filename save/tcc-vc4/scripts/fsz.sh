#!/bin/bash
# fsz.sh S O outdir : build vc4-tcc with inline thresholds S/O, compile B1 files, list function sizes
cd ~/rpi-project/tcc-vc4/opt/tinycc
sed -i "s/^#define VC4_INLINE_SMALL [0-9]*/#define VC4_INLINE_SMALL $1/; s/^#define VC4_INLINE_ONCE [0-9]*/#define VC4_INLINE_ONCE $2/" tccgen.c
make -s vc4-tcc >/dev/null 2>&1
mkdir -p $3; cd ../rof-fat/bootcode
for m in arm clock fat fdt libc main monitor printf sd sdram timer uart; do
  ../../tinycc/vc4-tcc -B../../tinycc -I. -I.. -I../vc4_include -DMONITOR=1 -D__VIDEOCORE4__ -c $m.c -o $3/$m.o
  ~/rbc-build/toolchains/prefix/bin/vc4-elf-nm -S --size-sort $3/$m.o | awk -v m=$m '$3~/[tT]/{print m, $4, strtonum("0x"$2)}'
done > $3/sizes.txt
