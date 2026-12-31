#!/bin/bash
# sweep.sh : inlining thresholds on vc4-inline2; one line per setting
cd ~/rpi-project/tcc-vc4/opt/tinycc
for so in "0 0" "12 60" "24 60" "24 120" "40 100" "40 200" "64 200"; do
  set -- $so
  sed -i "s/^#define VC4_INLINE_SMALL [0-9]*/#define VC4_INLINE_SMALL $1/; s/^#define VC4_INLINE_ONCE [0-9]*/#define VC4_INLINE_ONCE $2/" tccgen.c
  r=$(../bench.sh . 2>&1)
  ok=$(echo "$r" | grep -c "rc=0")
  b1=$(grep "^total" boot.log | awk '{print $3}')
  b4=$(grep "fat.c tcc:" fat.log | awk '{print $NF}')
  b3=$(grep "fb tcc:" fb.log | awk '{print $NF}')
  echo "small=$1 once=$2 ok=$ok/5 B1=$b1 B4=$b4 B3s=$b3"
done
sed -i "s/^#define VC4_INLINE_SMALL [0-9]*/#define VC4_INLINE_SMALL 12/; s/^#define VC4_INLINE_ONCE [0-9]*/#define VC4_INLINE_ONCE 60/" tccgen.c
