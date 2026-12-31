#!/bin/bash
# VC4 backend check on real firmware code (SPDX-License-Identifier:
# LGPL-2.1-or-later): compile C files of the firmware's bootcode/ with
# vc4-tcc and with vc4-elf-gcc -Os, compare the sizes, and link the TCC
# objects into the real bootcode build (MONITOR=1) in place of GCC's.
# A second GCC build with -O2 in place of -Os is the speed baseline
# (tinycc #13, benchmark B1 size column; its bootcode.bin is the GCC -O2
# image for B2/B3 on the Pi).
#
#   tests/vc4/bootcode-build.sh <rpi-open-firmware checkout> [vc4-prefix]
#
#   TCC_FILES="fat"   which files TCC compiles (default: every C file and
#                     every .S file, so only the link is left to vc4-elf-ld;
#                     names with .S are assembled, e.g. "fat start.S")
#   LINK=tcc          link with vc4-tcc itself instead of vc4-elf-ld (needs
#                     every file through TCC and fat-boot a8bcbe7 or later,
#                     whose code uses __start_X/__stop_X symbols); the checks
#                     of linker.ld (ASSERT) are done on the -Wl,-Map output
#   KEEP=dir          keep bootcode-tcc.{elf,bin}, the TCC objects and the
#                     GCC images bootcode-gcc-Os.bin, bootcode-gcc-O2.bin there
#   GCC_O2=0          skip the GCC -O2 build
#   FUNCS=n           also list the n functions where vc4-tcc's code is
#                     largest against GCC -Os (bytes and factor; "-" in
#                     the GCC column: GCC inlined or dropped the function)
#   MONITOR=0         the release build instead of the monitor build
#   ROF_MAKE="..."    more make variables for bootcode/, e.g. "BOOT=1 HDMI=1"
#                     (with MONITOR=0: the boot build with diag.c, #66)
#
# The checkout needs bootcode/ (branch fat-boot or later) and the upstream
# headers at the top (hardware.h, vc4_include/); bootcode's Makefile looks
# for them in ../firmware, so the script adds a firmware -> . link if needed.
# Uses newlib's stdint.h from the vc4 toolchain (TCC ships none).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tcc_dir=$(cd "$here/../.." && pwd)
fw=$(cd "$1" && pwd)
monitor=${MONITOR:-1}
read -ra rofmake <<< "MONITOR=$monitor ${ROF_MAKE:-}"
prefix=${2:-vc4-elf-}
newlib=$(dirname "$(dirname "$(command -v "${prefix}gcc")")")/vc4-elf/include
out=$(mktemp -d)
o2=
trap 'rm -rf "$out" ${o2:+"$o2"}' EXIT

[ -e "$fw/firmware" ] || ln -s . "$fw/firmware"
cd "$fw/bootcode"
# from clean: build/ decides which files are compared, and a build with
# another MONITOR may have left more there
make -s clean >/dev/null
make -s "${rofmake[@]}" CROSS_COMPILE="$prefix" >/dev/null
# the -D options the Makefile gives GCC (MONITOR, HDMI, MBOX_TRACE, ...),
# so both compilers see the same configuration; BUILD_ID stays "tcc".
# eval splits CFLAGS as make's shell would, so quoted values such as
# -DBUILD_ID='"..."' stay one word; the text comes from the checkout's own
# Makefile (as trusted as running make on it), not from outside input.
defs=()
eval "set -- $(make -pn "${rofmake[@]}" CROSS_COMPILE="$prefix" 2>/dev/null | sed -n 's/^CFLAGS := //p')"
for a; do case $a in -DBUILD_ID=*) ;; -D*) defs+=("$a") ;; esac; done
[ ${#defs[@]} -gt 0 ] || { echo "no -D options in bootcode/Makefile's CFLAGS (make -pn found no 'CFLAGS :=' line?)" >&2; exit 1; }
# the same bootcode with -O2: a copy of bootcode/ with the Makefile's -Os
# changed, next to bootcode/ so that its ../firmware includes resolve
if [ "${GCC_O2:-1}" != 0 ]; then
	o2=$fw/bootcode-o2.tmp
	rm -rf "$o2"
	cp -r "$fw/bootcode" "$o2"
	rm -rf "$o2/build"
	sed -i 's/ -Os / -O2 /' "$o2/Makefile"
	grep -q ' -O2 ' "$o2/Makefile" || { echo "bootcode/Makefile has no ' -Os ' to change" >&2; exit 1; }
	make -s -C "$o2" "${rofmake[@]}" CROSS_COMPILE="$prefix" \
		BUILD_ID="$(git -C "$fw" describe --always --dirty 2>/dev/null || echo unknown)-O2" >/dev/null
fi
files=${TCC_FILES:-$(cd build && ls *.c.o *.S.o | sed 's/\.c\.o$//; s/\.o$//')}

text() { "${prefix}size" "$1" | awk 'NR==2 { print $1 }'; }
echo "text sizes of the ${rofmake[*]} build"
printf '%-10s %8s %8s %6s %8s %6s\n' file "GCC -Os" TCC factor "GCC -O2" factor
gt=0 tt=0 g2t=0 objs=$(cd build && ls *.c.o *.S.o)
for f in $files; do
	case $f in
	*.S)	src=$f obj=build/$f.o
		"$tcc_dir/vc4-tcc" ${TCCFLAGS-} -B"$tcc_dir" -I. -I.. -I../vc4_include \
			-D__VIDEOCORE4__ -c "$f" -o "$out/$f-tcc.o" ;;
	*)	src=$f.c obj=build/$f.c.o
		"$tcc_dir/vc4-tcc" ${TCCFLAGS-} -B"$tcc_dir" -nostdinc -I"$tcc_dir/include" \
			-I"$newlib" -I. -I.. -I../vc4_include "${defs[@]}" \
			-DBUILD_ID='"tcc"' -c "$src" -o "$out/$f-tcc.o" ;;
	esac
	g=$(text "$obj") t=$(text "$out/$f-tcc.o") g2=0
	[ -z "$o2" ] || g2=$(text "$o2/$obj")
	gt=$((gt + g)) tt=$((tt + t)) g2t=$((g2t + g2))
	awk -v f="$f" -v g="$g" -v t="$t" -v g2="$g2" \
		'BEGIN { printf "%-10s %8d %8d %6.2f %8d %6.2f\n", f, g, t, t / g, g2, g2 ? t / g2 : 0 }'
	objs=$(echo "$objs" | grep -vx "${obj#build/}" || true)
done
awk -v g="$gt" -v t="$tt" -v g2="$g2t" \
	'BEGIN { printf "%-10s %8d %8d %6.2f %8d %6.2f\n", "total", g, t, t / g, g2, g2 ? t / g2 : 0 }'

# per function: code symbols (t/T) with their sizes, TCC against GCC -Os.
# A function GCC has no symbol for was inlined into its callers (or
# dropped); those are summed apart, since their code is in other rows.
if [ "${FUNCS:-0}" -gt 0 ]; then
	funcs() { "${prefix}nm" -S -t d "$1" | awk -v f="$2" '$3 ~ /^[tT]$/ && NF == 4 { print f, $4, $2 + 0 }'; }
	for f in $files; do
		case $f in *.S) continue ;; esac
		funcs "build/$f.c.o" "$f" | sed 's/^/G /'
		funcs "$out/$f-tcc.o" "$f" | sed 's/^/T /'
	done > "$out/funcs"
	echo
	echo "$FUNCS functions with the largest TCC - GCC -Os difference"
	printf '%-10s %-24s %8s %8s %6s %7s\n' file function "GCC -Os" TCC factor diff
	awk '{ k = $2 " " $3; if ($1 == "G") g[k] = $4; else t[k] = $4 }
	     END { for (k in t) if (k in g) print t[k] - g[k], k, g[k], t[k] }' "$out/funcs" |
		sort -k1,1nr | head -n "$FUNCS" |
		awk '{ printf "%-10s %-24s %8d %8d %6.2f %+7d\n", $2, $3, $4, $5, $5 / $4, $1 }'
	echo
	echo "inlined or dropped by GCC -Os, kept as functions by TCC (largest $FUNCS)"
	awk '{ k = $2 " " $3; if ($1 == "G") g[k] = $4; else t[k] = $4 }
	     END { for (k in t) if (!(k in g)) print t[k], k }' "$out/funcs" |
		sort -k1,1nr | awk -v n="$FUNCS" '
		NR <= n { printf "%-10s %-24s %8d\n", $2, $3, $1 }
		{ c++; b += $1 }
		END { printf "%d functions, %d bytes in TCC\n", c, b }'
fi

# start.S first: its code is the image's first bytes
tccobjs=$(for f in $files; do echo "$out/$f-tcc.o"; done | sort -t/ -k99 |
	awk '/\/start\.S-tcc\.o$/ { print; next } { r = r $0 "\n" } END { printf "%s", r }')
if [ "${LINK:-ld}" = tcc ]; then
	[ -z "$objs" ] || { echo "LINK=tcc needs every file through TCC, left: $objs" >&2; exit 1; }
	"$tcc_dir/vc4-tcc" ${TCCFLAGS-} -B"$tcc_dir" -nostdlib -static -Wl,-Ttext=0x80000000 \
		-Wl,--section-alignment=4 -Wl,--oformat=binary \
		-Wl,-Map="$out/bootcode-tcc.map" -o "$out/bootcode-tcc.bin" $tccobjs
	# linker.ld's checks, on the map
	sym() { awk -v n="$1" '$3 == n && $1 != "S" { print $1 }' "$out/bootcode-tcc.map"; }
	sec() { awk -v n="$1" '$1 == "S" && $4 == n { print $2 }' "$out/bootcode-tcc.map"; }
	for n in __start_bss __stop_bss __start_tramp __stop_tramp; do
		[ -n "$(sym $n)" ] || { echo "map: $n missing" >&2; exit 1; }
	done
	[ "$(sec .text.start)" = 80000000 ] ||
		{ echo "map: .text.start not at 0x80000000" >&2; exit 1; }
	(( 16#$(sym __stop_bss) <= 0x80018000 )) ||
		{ echo "bootcode leaves less than 12 KB of stack" >&2; exit 1; }
	(( 16#$(sym __stop_tramp) - 16#$(sym __start_tramp) <= 0x800 )) ||
		{ echo "chain trampoline over 2 KB" >&2; exit 1; }
	echo "linked by vc4-tcc: .text.start at 0x80000000, bss ends 0x$(sym __stop_bss), trampoline $(( 16#$(sym __stop_tramp) - 16#$(sym __start_tramp) )) bytes"
else
	(cd build && "${prefix}gcc" -nostdlib -nostartfiles -Wl,--build-id=none \
		-T ../linker.ld $objs $tccobjs -lgcc -o "$out/bootcode-tcc.elf")
	"${prefix}objcopy" -O binary "$out/bootcode-tcc.elf" "$out/bootcode-tcc.bin"
fi
printf 'bootcode.bin (%s): GCC %d bytes, with TCC objects %d bytes\n' "${rofmake[*]}" \
	"$(stat -c %s build/bootcode.bin)" "$(stat -c %s "$out/bootcode-tcc.bin")"
cp build/bootcode.bin "$out/bootcode-gcc-Os.bin"
if [ -n "$o2" ]; then
	cp "$o2/build/bootcode.bin" "$out/bootcode-gcc-O2.bin"
	printf 'bootcode.bin (%s) with GCC -O2: %d bytes\n' "${rofmake[*]}" "$(stat -c %s "$out/bootcode-gcc-O2.bin")"
	rm -rf "$o2"
fi
if [ -n "${KEEP:-}" ]; then
	mkdir -p "$KEEP"
	cp "$out"/* "$KEEP/"
	echo "kept in $KEEP"
fi
