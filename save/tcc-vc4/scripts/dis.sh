#!/bin/bash
# dis.sh <tinycc dir> <file> <function> : vc4-tcc disassembly of one function of the fat-boot bootcode
P=$HOME/rbc-build/toolchains/prefix/bin/vc4-elf-
T=$(cd $1 && pwd); N=$(dirname $(dirname $(command -v ${P}gcc || echo ${P}gcc)))/vc4-elf/include
cd $HOME/rpi-project/tcc-vc4/opt/${ROF:-rof-fat}/bootcode
o=$(mktemp); $T/vc4-tcc -B$T -nostdinc -I$T/include -I$N -I. -I.. -I../vc4_include -DMONITOR=1 -c $2.c -o $o && ${P}objdump -d $o | awk "/<$3>:/,/^\$/"; rm -f $o
