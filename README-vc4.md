# TinyCC with a VideoCore IV (VPU) backend

VideoCore IV backend of this TinyCC fork, for the redox-rpi open Pi firmware.
Decisions and licence: [docs/vc4-decisions.md](docs/vc4-decisions.md);
the parts of the backend: [docs/vc4-components.md](docs/vc4-components.md).

What it covers: the integer subset (load/store, arithmetic, compares,
branches, calls, frames, variadic functions, struct return), a VC4
assembler for `.S` files and inline asm, and TCC's own linker. The
firmware's whole `bootcode.bin` (C and `.S`) is compiled, assembled and
linked by `vc4-tcc` alone (`-nostdlib -static -Wl,-Ttext=0x80000000
-Wl,--oformat=binary`), given a bootcode that uses `__start_X`/`__stop_X`
section symbols instead of linker-script ones, and the result boots on
the Pi. Not covered: float, `long long`, struct
arguments and VLAs.
`vc4-tcc -c` writes ELF objects (`EM_VIDEOCORE3`, RELA) that also link with
`vc4-elf-ld` from the vc4-toolchain. TCC has no linker scripts: no VMA/LMA
split, no `ASSERT`; `-Wl,-Map=FILE` writes the final section and symbol
addresses so a build script can do such checks.

## Files

| File | What |
|---|---|
| `vc4-enc.h` | instruction encoder (16/32/48-bit forms) |
| `vc4-gen.c` | code generator; ABI as the vc4 GCC port |
| `vc4-asm.c` | assembler: the common integer instructions in vc4 gas syntax, inline asm (`r`, `i`, `m` constraints, clobbers) |
| `vc4-link.c` | relocations (`R_VC4_32`, `IMM32`, `PCREL27_MUL2`, `PCREL23_MUL2`, `PCREL27`) |
| `tests/vc4/enc-test.py` | every encoder form against `vc4-elf-objdump` and, where it picks the same form, `vc4-elf-as` |
| `tests/vc4/asm-test.sh`, `asm-test.S` | the assembler against `vc4-elf-as`: both objects linked at the same addresses must give the same bytes |
| `tests/vc4/bootcode-build.sh` | compiles the firmware's `bootcode/` C and `.S` files (all, or `TCC_FILES=…`), compares sizes with GCC `-Os` per file and with a second GCC build at `-O2` (the speed baseline of [#13](https://github.com/redox-rpi/tinycc/issues/13); `GCC_O2=0` skips it, `KEEP=dir` keeps both GCC images), links them into the bootcode build with vc4-elf-ld, or with `LINK=tcc` by vc4-tcc (linker.ld's checks done on the `-Wl,-Map` output) |
| `tests/vc4/abi-sim.sh`, `abi-test.c`, `abi-main.c` | ABI and code generation test: the host build and the TCC build run in resim must print the same |
| `tests/vc4/sim-rt.c` | `printf` on the mini UART for test programs in resim |
| `tests/vc4/sim-crt.S`, `sim-libc.c` | start file and `mem*`/`strlen` for test programs built and linked by vc4-tcc alone; `abi-sim.sh` and `fat-sim.sh` run such an "all TCC" build too |
| `tests/vc4/fb-sim.sh`, `fb-sim-main.c` | the firmware's `fb_pattern` and `crc32` (B3s of tinycc#13), built by vc4-tcc and by GCC `-Os`, in resim against a host build; `BENCH=1` prints the instruction counts |
| `tests/vc4/fat-sim.sh`, `fat-sim-main.c` | runs TCC's `fat.c` in the resim simulator (vc4emul) on FAT16 and FAT32 card images; every file must load with the right size and checksum; `BENCH=1` counts the instructions of `fat.c` from GCC `-Os`, GCC `-O2` and TCC (benchmark B4) |

## Build and test

```bash
./configure --config-bcheck=no --config-backtrace=no
make vc4-tcc
python3 tests/vc4/enc-test.py /path/to/prefix/bin/vc4-elf-
tests/vc4/bootcode-build.sh /path/to/rpi-open-firmware /path/to/prefix/bin/vc4-elf-
tests/vc4/abi-sim.sh /path/to/prefix/bin/vc4-elf- /path/to/vc4emul
tests/vc4/asm-test.sh /path/to/prefix/bin/vc4-elf-
tests/vc4/fat-sim.sh /path/to/rpi-open-firmware /path/to/prefix/bin/vc4-elf- /path/to/vc4emul
tests/vc4/fb-sim.sh /path/to/rpi-open-firmware /path/to/prefix/bin/vc4-elf- /path/to/vc4emul
```

The firmware checkouts and the toolchain are those pinned in
`tests/vc4/ci/pins.sh`; the `vc4` workflow runs exactly these steps, and
`abi-sim`, `fat-sim`, `bootcode-build` and `bs-sim` a second time with
`TCCFLAGS=-O2`. `TCCFLAGS` passes flags to every vc4-tcc call of the
`tests/vc4` scripts (and `csmith-diff.sh`).

vc4emul comes from [redox-rpi/resim](https://github.com/redox-rpi/resim),
our fork of resim, at the revision in `tests/vc4/ci/pins.sh`. The fork
builds with current g++ and CMake, executes `asr`, `bitflip`, `switch`,
`abs`, `mulhd.uu` and `signext` as the VPU does, and has an instruction
counter (`VC4EMUL_COUNT`, used by `BENCH=1`) and a pc profile
(`VC4EMUL_PROF`, used by `fat-sim.sh PROF=dir`). It has no `ldsb`, so
vc4-tcc loads signed bytes with `ldb` and `signext r,7`. `stm r6-r7,lr`
stores lr at the top in resim; vc4-tcc's variadic prologue therefore saves
r6, r7 and lr one by one.

## Differential test with random programs (csmith)

`tests/vc4/csmith-diff.sh <vc4-prefix> <vc4emul> [count]`
([#3](https://github.com/redox-rpi/tinycc/issues/3)): csmith writes programs in the supported integer subset
(`--no-float --no-longlong --no-math64 --no-bitfields --no-packed-struct`);
each is built by host gcc and by vc4-tcc, the vc4-tcc build runs in
resim, and the `checksum =` lines must be the same. Programs vc4-tcc
rejects as "not supported" (struct arguments, …) count as unsupported, not
as mismatches; a compiler error on valid C, a crash in resim or a
different checksum count as mismatches, and the program is kept
(`KEEP=dir`) for reduction with creduce. Results: one JSON line, printed
last and appended to `OUT=file`:

    {"kind":"csmith","date":…,"week":"<ISO week>","tinycc":"<head>","csmith":"<version>",
     "seed":…,"programs":…,"same":…,"mismatches":…,"unsupported":…,"timeouts":…,
     "host_failures":…,"resim_gaps":…,"kept":"<dir>"}

Other knobs: `CSMITH`, `CSMITH_INC` (csmith.h), `SEED`, `JOBS` (default
nproc), `TIMEOUT` (default 10 s per run). resim runs about 20 M VC4
instructions per second per core. Before a mismatch becomes a bug, build
the program with vc4-elf-gcc too (`-fno-jump-tables`, in resim where it
has no `ldsb`): when GCC's build agrees with TCC's, it is a resim gap.
csmith itself is not part of this
repository.

Weekly run: `tests/vc4/csmith-weekly.sh`, started by the systemd user
units `csmith-weekly.service` and `.timer` (Tuesday 12:00 UTC) on the
build host. It builds vc4-tcc from the newest `main` in a clone of its own,
runs 1,000 programs (seed from the ISO week, `TIMEOUT=30`) and appends the
JSON line to `tcc.jsonl` in redox-rpi/pi-tests. Kept mismatches are
reduced by hand with `csmith-reduce.sh` into an issue and a test.

## Optimisations

Two goals ([#14](https://github.com/redox-rpi/tinycc/issues/14)): `-O2`
(or `-O3`) asks for the fastest code, anything else (`-Os`, `-O1`, no
flag) for the smallest. They differ in one place, unrolling, marked below; every
other optimisation makes code both smaller and faster and runs for both.
On the Pi `-O2` is not yet faster than `-Os` (see
[vc4-components.md](docs/vc4-components.md), Goals), so `-Os` stays the
default.

What vc4-tcc does beyond TinyCC's usual code:
- loops: the `for` increment and the loop condition are compiled after the
  body (tokens saved), the condition as "jump back if true"; a short
  condition also at the top as the entry test (up to 3 tokens, enough for
  `i < n`), a longer one is reached by a jump on entry. A lone `x++` increment becomes `++x`.
  Expressions with `enum`, `struct`, `union` or `{` keep TCC's usual order
  (scope rules).
- register variables: before a function is compiled, its body's tokens
  are scanned (then replayed); names are weighted by use, ×8 per loop
  level, and the 32 heaviest that are declared as something a register
  can hold (`int`, pointers, `char`, `short`, `_Bool`), are not file-scope
  names, never follow a unary `&` and are not inline asm operands become
  candidates. Their locals and parameters live in r8-r23 (callee-saved;
  the heaviest in r8-r15 with the 16-bit forms), and a block's registers
  are reused after it ends. The prologue's `stm r6-r7,lr` is widened in
  place to `stm r6-r(7+n),lr`, the epilogue's `ldm` likewise, so a
  function without them costs nothing. None in variadic functions or
  functions with stack arguments. Values live across a call go to a free
  r8+ register instead of the frame.
- leaf functions (no call in the body): parameters and locals stay in
  r0-r3 with no saves; a function that does not use its frame gets no
  frame set-up.
- `*p++` loads and stores use the post-increment forms
  (`ldb r1,(r9++)`); `x++`/`--x` on a register variable is one `add`; a
  store into one retargets the instruction that computed the value.
- compare and branch are fused (`b<cc> ra,rb/#imm,target`), and the loop
  bottom `add rd,#i; cmp; b<cc>` becomes `addcmpb<cc> rd,#i,rs,top`.
- idioms: `-(x & 1)` is `signext rd,ra,0`; `(uint16_t)x` and `(uint8_t)x`
  are `bmask`; `and`/`or` with one-bit masks are `bmask`/`bset`/`bclr`.
- constants: every ALU op uses its `#simm16` or `#imm32` form; globals are
  one 48-bit `ld/st rd,(pc+sym)` (R_VC4_PCREL27), as GCC does.
- frame: r7 points 64 bytes below the frame top, so the first 16 local
  words use the 16-bit `ld/st rd,(r7+off)` form; `add sp,#-size` is the
  4-byte `#simm16` form; `st rX,(r7+n)` directly followed by
  `ld rY,(r7+n)` becomes `mov rY,rX` or nothing.
- `p[i]` for bytes: `add rB,ra,rb; ldb rd,(rB)` becomes `ldb rd,(ra+rb)`.
- loop placement (#40: a function with a tight loop that would sit badly
  in the VPU's 32-byte fetch blocks moves by 2-30 bytes) is off for both
  goals; `-DVC4_LOOP_PLACEMENT=1` builds it in (#14, Tests 1385, 1387).
- complete unrolling, `-O2` only: `for (k = C0; k < C1; k++)` and
  similar loops with constant bounds that run at most 8 times become
  copies of the body with `k` a constant in each (192 body tokens at
  most); not when the body has `break`, `continue`, `goto`, labels, an
  inner loop or changes `k`.

How far this is from GCC, and what could come next, is in
[docs/vc4-optimisations.md](docs/vc4-optimisations.md) and
[#16](https://github.com/redox-rpi/tinycc/issues/16). The numbers come from
the tests: `bootcode-build.sh` prints the code size per file against GCC
`-Os` and `-O2` (and with `FUNCS=n` per function), `fat-sim.sh BENCH=1`
and `fb-sim.sh BENCH=1` print instruction counts; the CI log of the `vc4`
workflow shows all of them.

`tests/vc4/tests2-diff.sh` runs TinyCC's tests/tests2 programs in resim,
compiled by this vc4-tcc and by an older reference build, and compares the
outputs; programs that use floats, `long long` division or more of printf
than sim-rt has are left out.

## Changes outside the VC4 files

- `tccasm.c`: `.irp` (expanded on the source text, as gas does) and
  `.incbin`; for VC4, `.align N` means 2^N bytes, as in the vc4 GNU
  assembler.
- `tccpp.c`: `#` starts an immediate in VC4 assembly, not a comment (as
  for ARM).
- `tccgen.c`, `tcc.h`: `__attribute__((section))` on a prototype also
  applies to the function's later definition (GCC does this; TCC put the
  code in `.text`), and a section that gets function code is marked
  executable.
- `tccgen.c`: loops with the condition at the end, for
  VC4 or with `-DTCC_LOOP_ROTATE` (native `make test` passes with it; such
  a TCC builds itself reproducibly when both stages get the define:
  `make test`'s `tccb` compiles stage 2 without `--extra-cflags`, so with
  the define given only through `configure` its compare fails). With
  `-O2`, short loops with constant bounds are unrolled completely
  (`tok_str_tokens()` in `tccpp.c` reads the saved tokens; tests2
  passes with `-DTCC_LOOP_ROTATE` and `-O2`). A short
  loop condition is compiled twice (entry test and loop end), so a warning
  in it is printed twice; `gind()` marks jump targets for
  vc4-gen.c's store-to-load forwarding (`vc4_label_ind`, declared in
  `tcc.h`). For VC4 only: the register-variable scan before
  `gen_function` (`regvar_ids`), hooks for `++`/`--`
  (`vc4_inc_regvar`) and the loop branch (`vc4_loop_branch`), no `i*1`
  for byte pointers, and (tinycc#16) `vc4_vpop` in `vpop()`,
  `vc4_inc_flush` at each statement in `block()` and `vc4_note_asm` in
  `asm_gen_code` for the pending post-increment; the scan also counts a
  parameter used once as twice and sets `regvar_leaf` (no call seen),
  and `&&label` calls `vc4_note_label_addr` (no branch relaxation in that
  function). `tcc.h`: for VC4 `reg_classes` is not `const`, so a leaf
  function can take r0–r3 out of allocation. `tccpp.c` gets
  `tok_macro_top()`.
- `tccelf.c`: `-Wl,-Map=FILE` (parsed but unused before) writes the
  output's sections and global symbols with their final addresses; for
  VC4, code sections come first in the image, so the first object's code
  lands at `-Ttext` as with a linker script.

## Licence

LGPL-2.1-or-later, as TinyCC. The VC4 encoding is our own: worked out
from the output of the VC4 GNU assembler and disassembler, used as black
boxes, and checked against them by `tests/vc4/enc-test.py`. No tables or
code are taken from GNU binutils (GPLv3).
