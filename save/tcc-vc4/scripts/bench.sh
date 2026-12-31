#!/bin/bash
# bench.sh <tinycc dir> : build vc4-tcc, run B1 (bootcode LINK=tcc FUNCS), B4, B3s, abi, fat
set -u
O=$HOME/rpi-project/tcc-vc4/opt
P=$HOME/rbc-build/toolchains/prefix/bin/vc4-elf-
E=$O/resim/build/vc4emul/vc4emul
cd "$1" || exit 1
L=$PWD/bench.log; : > $L
( [ -f config.mak ] || ./configure > /dev/null ) && nice -n 10 make vc4-tcc > /dev/null 2>>$L || { echo "build FAIL"; tail $L; exit 1; }
nice -n 10 tests/vc4/abi-sim.sh $P $E > abi.log 2>&1; echo "abi rc=$? $(tail -1 abi.log)"
nice -n 10 tests/vc4/asm-test.sh $P > asm.log 2>&1; echo "asm rc=$? $(tail -1 asm.log)"
BENCH=1 nice -n 10 tests/vc4/fat-sim.sh $O/rof-fat $P $E > fat.log 2>&1; echo "fat rc=$?"; grep -i "insn\|instr\|pass\|fail" fat.log | tail -4
BENCH=1 nice -n 10 tests/vc4/fb-sim.sh $O/rof-fb $P $E > fb.log 2>&1; echo "fb rc=$?"; grep -i "insn\|instr\|pass\|fail" fb.log | tail -5
cp $O/bootcode-funcs.sh tests/vc4/.bb-funcs.sh; GCC_O2=0 LINK=tcc FUNCS=${FUNCS:-15} nice -n 10 bash tests/vc4/.bb-funcs.sh $O/rof-fat $P > boot.log 2>&1; echo "boot rc=$?"; tail -${BT:-6} boot.log
