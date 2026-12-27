# TinyCC VC4: the components

This page describes the parts of the VC4 backend, what each one does and
how they fit together. Decisions and licence: [vc4-decisions.md](vc4-decisions.md).
Build commands and size/speed numbers: [`README-vc4.md`](../README-vc4.md).

The firmware build stays on GCC 6.2.1. vc4-tcc is our own, independent
toolchain, tested every night next to it (redox-rpi WBS 2.15).

## The pipeline

```
 bootcode/*.c, *.S        vc4-tcc -c                 vc4-tcc (linker)
 (rpi-open-firmware) ───► tccpp → tccgen ─► objects ───► bootcode.bin ──► Pi
                          vc4-gen / vc4-asm   (ELF,      vc4-link
                          vc4-enc.h           EM 137)    -Wl,-Map
```

1. **Preprocessor and parser** (TinyCC's own `tccpp.c`, `tccgen.c`) turn C
   into calls to the backend, one expression at a time. TinyCC has no
   intermediate representation and no optimiser: it emits code while it
   parses.
2. **Backend** (`vc4-gen.c`) turns those calls into VC4 instructions;
   `vc4-asm.c` does the same for `.S` files and inline asm. Both write the
   bytes through `vc4-enc.h`.
3. **Objects** are ELF files of type `EM_VIDEOCORE3` (137) with RELA
   relocations. They link with GCC's objects and with `vc4-elf-ld`.
4. **Linker** (TinyCC's `tccelf.c` with `vc4-link.c`) puts the objects at
   0x80000000 and writes a flat binary. `-Wl,-Map=FILE` lists the final
   addresses, so the checks of the firmware's `linker.ld` can run on it.

## vc4-enc.h: the instruction encoder

All instruction encodings live in this one header, as small inline
functions such as `vc4_alu16`, `vc4_alu32i` or `vc4_ldst48`.
The VC4 has 16-, 32- and 48-bit instructions:

| Length | Used for |
|---|---|
| 16 bit | `mov`/`add`/… between r0–r15, small immediates (0–31), `ld/st rd,(rs+0..60)`, `b<cc>` within ±128 bytes, `stm`/`ldm` (push/pop) |
| 32 bit | three-operand ALU ops on r0–r31, `#simm16`, `ld/st` with larger offsets, indexed `ldb rd,(ra+rb)`, `b<cc>` within ±8 MB, `bl`, `addcmpb<cc>` |
| 48 bit | 32-bit immediates (`mov`, ALU ops), `ld/st rd,(pc+sym)` |

The encoding is our own work. `tests/vc4/enc-test.py` checks every form
the backend can emit (290 forms) against the GNU assembler and
disassembler, used only as black boxes (licence: [vc4-decisions.md](vc4-decisions.md)).

## vc4-gen.c: the code generator

TinyCC calls a fixed set of backend functions (`load`, `store`,
`gen_opi`, `gfunc_call`, `gfunc_prolog`, `gfunc_epilog`, the jump
functions). `vc4-gen.c` implements them for the VPU.

**ABI**, as in the vc4 GCC port, so TCC and GCC code can call each other:
- arguments in r0–r5, further ones on the stack; result in r0 (r0:r1);
  structs returned through a hidden pointer in r0
- r6–r23 are saved by the called function; sp is r25, lr r26
- variadic functions take their arguments the same way

**Registers in TCC's sense:** r0–r5 are the registers TinyCC allocates
for expressions; r6 is a scratch register; r7 is the frame pointer.

**Frame:** the prologue is `stm r6-r7,lr,(--sp)`, then `add r7,sp,-64`,
then `add sp,#-size`. r7 points 64 bytes below the top of the frame, so
the first 16 locals are in reach of the short 16-bit `ld/st rd,(r7+0..60)`.
A function that never reads r7 has no frame (#16): the two `add`s are
dropped at the end of the function and the epilogue does not restore sp.
A leaf function with nothing to save has no `stm`/`ldm` at all and ends
in `rts`.

**Goals** ([#14](https://github.com/redox-rpi/tinycc/issues/14)):
`-O2` or higher (`tcc_state->optimize >= 2`) chooses speed, anything
else size. Only complete unrolling depends on it; the other
optimisations below make code smaller and faster at once and run for
both. Loop placement is off for both (`-DVC4_LOOP_PLACEMENT=1` builds it
in): on the Pi `-O2` with it was 0.7 % slower in `bs` than `-Os` without
it and not faster elsewhere (pi-tests 1385, 1387). A longer duplicated
loop entry test for `-O2` (8 tokens) was dropped too: about 170 bytes for
0.05 % fewer instructions in resim.

On the Pi `-O2` is not yet faster than `-Os`, so `-Os` stays the
default. In `fb` and `fl` the two builds are as fast as each other
(pi-tests 1385, 1387). `bs` is 0.7–1.1 % slower with every `-O2` build
so far (pi-tests 1390–1397), even with `bootscreen.c` the same code at
the same addresses, without UART output in the timing, with the data
moved as `-O2` moves it, and with the boot screen's data aligned to 32
bytes. The cause was not found; the hunt stopped there (#14).

**Optimisations** (all inside the backend unless noted):
- *Register variables* (#16). Before a function is compiled, `tccgen.c`
  scans its tokens once and weights each name by use (×8 per loop level).
  The scan follows declarations: names declared only as arrays, statics,
  structs or floating point, names whose address is taken (`&`), names in
  inline asm operands and file-scope names are left out. Up to 32 names
  are ranked; the locals and parameters among them get one of the 16
  registers r8–r23 as they are declared, the heaviest r8–r15 (16-bit
  forms, fused branches). At the end of a block its variables' registers
  are free for the next declarations. `int`, pointers, `char`, `short`
  and `_Bool` qualify; the small types are kept zero or sign extended in
  their register, as a load would give them. To save the registers, the
  prologue's `stm r6-r7,lr` is widened in place to `stm r6-r(7+n),lr`
  (and the epilogue's `ldm` too), so functions without register
  variables cost nothing extra; n = 14 (`stm r6-r21`) is not used, as
  that encoding is a special case in resim and r6–r22 is saved instead.
  Not used in variadic functions. Stack arguments (more than six
  argument words) lie above the saved registers, whose number is known
  only at the end: the prologue copies each word with a 32-bit
  `ld rd,(r7+off)` into its frame slot or register variable, and the
  epilogue patches `off` once the push is fixed (#44: the boot screen's
  `text()` with eight arguments had kept everything in memory and drew
  4x slower than GCC's build on the Pi, Test 1324).
  Inline asm is allowed: its operands are in r0–r5, and r8–r23 it
  clobbers are saved around it. A parameter used once counts as used
  twice: it arrives in a register, and moving it to r8.. costs no more
  than storing it.
- *Values across calls* (#16): a value computed before a call and used
  after it (an argument evaluated before a later call, the left side of
  `a + f()`) moves to a free r8+ register instead of a frame slot, and
  argument registers are filled by moves instead of spills where they
  are already in use. The same move replaces the frame slot when
  `get_reg()` runs out of r0–r5 (a leaf keeps its first parameters in
  r0–r3, leaving r4 and r5) and for the values below a `?:`, which must
  be in the same place after either branch
  ([#48](https://github.com/redox-rpi/tinycc/issues/48)).
- *Leaf functions* (#16): the same scan notes whether the body may call
  (a name, `]` or a non-cast `)` before `(`; an initializer or compound
  literal; struct/union, `long long` or floating point types, also
  through pointers and typedefs). A `{` after an if/while/for/switch
  header and `(T *)(addr)` casts (the firmware's `HW_REGISTER` macros) do
  not count; `goto` makes a function not a leaf. In a leaf the first four
  parameters the scan picked stay in r0–r3, picked locals take what the
  parameters leave of r0–r3, and those registers are then not allocated
  for expressions (r4, r5 remain). A store to a fixed address uses a free
  temporary instead of r6. A call that still comes in such a function
  stops the compile with an internal error, never wrong code.
- *Loop rotation* (`tccgen.c`): the loop condition is compiled after the
  body as "jump back if true", so one jump per iteration instead of three.
  A condition of up to 3 tokens (`i < n`) is also compiled at the top
  as the entry test; a longer one is reached by a jump on entry (#14).
- *Complete unrolling* (`tccgen.c`, `-O2` only, #14): a loop
  `for (k = C0; k OP C1; INC)` with an integer variable `k`, constants
  C0 and C1, OP one of `< <= != > >=` and INC `++k`, `--k`, `k += C`
  or `k -= C` that runs at most 8 times becomes its body that many
  times, `k` replaced by its value in each copy (a constant, which the
  backend folds: `a[k]` becomes `ld r,(rp+off)`), at most 192 body tokens
  over all copies. The init is read ahead and then compiled, the body is
  read ahead (a `{...}` block, or a statement up to its `;` with no
  `if`/`for`/`while`/`do`/`switch`) and given back to the parser when
  the loop stays a loop: `break`, `continue`, `goto`, labels, `case`,
  `static`, inline asm, an inner loop (its iterations dominate, so
  unrolling the outer one only adds bytes), `k` changed, `&k` or a possible declaration of
  `k` in the body. `k` gets its final value after the copies unless the
  loop head declared it. The firmware's `crc32` bit loop becomes eight
  copies of its 4 instructions (fb-sim: 15.6 % fewer instructions).
- *Fused loop branch:* `add rd,#i; cmp rd,rs; b<cc> top` at the end of a
  loop becomes one `addcmpb<cc> rd,#i,rs,top`, as GCC does.
- *Retargeting:* a value stored into a register variable is computed
  there directly (`add r9,r9,r1`, not `add r0,r9,r1; mov r9,r0`);
  `x++` on one is a single `add`; `*p`, `p->f` and `p[c]` with p in a
  register read through it directly (`ld r0,(r9+8)`), and an operation's
  result reuses a register variable operand's 16-bit form where it can.
- *Constants and globals:* every ALU op uses its immediate forms;
  one-bit masks become `bmask`/`bset`/`bclr`; globals are read with one
  `ld rd,(pc+sym)`.
- *Store-to-load forwarding:* `st rX,(r7+n)` directly followed by
  `ld rY,(r7+n)` becomes `mov rY,rX`, unless a jump target lies between.
- *Indexed bytes:* `p[i]` for bytes is one `ldb rd,(ra+rb)`.
- *Post-increment* ([#16](https://github.com/redox-rpi/tinycc/issues/16)):
  `*p++ = v` and `v = *p++` with p in a register variable are one
  `st/ld v,(rp++)`. `p++` leaves the old value as rp itself and the
  increment pending; a load or store through it folds the increment in,
  anything else that could see p first emits the `add`.
- *Fused compare and branch* (#16): at the end of each function
  (`vc4_relax`) `cmp ra,rb|#imm; b<cc> L` becomes one
  `b<cc> ra,rb|#imm,L` where it reaches (ra, rb in r0–r15, imm 0..63,
  ±1 KB or ±256 bytes with imm), and other jumps within ±128 bytes become
  16-bit. Forward targets are unknown while the code is emitted, so every
  jump is first 32-bit; relaxation only shrinks code, sites that no
  longer reach go back to the longer form until nothing changes. Skipped
  for functions with inline asm, debug or coverage code or labels whose
  address is taken. The loop-end test also uses the `#imm` form. An
  unconditional jump to the next instruction is dropped, and
  `b<cc> X; b Y; X:` becomes `b<!cc> Y` when nothing else jumps to the
  `b` (a `?:` whose first value needs no code, #48).
- *Loop placement* ([#40](https://github.com/redox-rpi/tinycc/issues/40)),
  off unless built with `-DVC4_LOOP_PLACEMENT=1` (#14): after relaxation, `vc4_align_loops` moves a function by 2–30 bytes
  (nops before it, never run) when one of its tight loops sits badly in
  the VPU's 32-byte fetch blocks. A tight loop is innermost, at most 32
  bytes, has no call and no access to a fixed address (hardware polling).
  It is slow when one of its instructions starts in the block after its
  head's block, and slower with its head at offset 30. When a function
  moves, the shift also prefers a loop that ends exactly at a block end.
  The `.text` of an object is 32-byte aligned only if it has such a loop. The rule and its Pi measurements are in
  [vc4-decisions.md](vc4-decisions.md).
- *Idioms* (#16): `-x` is `neg`, `-(x & 1)` is `signext rd,ra,0`,
  `(x << c) >> c` is `bmask`/`signext`, signed byte loads and casts are
  `ldb` + `signext r,7`.

`long long` (rpi-open-firmware #66, the GPU monitor's 64-bit counters
and divisions): as GCC, an argument is two words, low first, in the next
two registers with no alignment, split between r5 and the stack when it
starts in r5; the result is in r0:r1. `+` and `-` work without a carry
flag (the carry is `R < L1`), `*` uses `mulhd.uu` for the high word,
division calls libgcc's helpers. Struct copies call `memcpy`, as GCC's
code does (the firmware has no `memmove`).

Not supported yet: float, struct arguments, VLAs.

## vc4-asm.c: assembler and inline asm

Assembles `.S` files and `asm()` statements in the syntax of the vc4 GNU
assembler. It knows the common integer instructions (moves, ALU ops,
loads and stores, branches, `rts`, `di/ei`, `sleep`, `version`) and the
data directives TinyCC's generic assembler (`tccasm.c`) provides, plus
`.irp` and `.incbin`, which we added there. Inline asm supports the `r`,
`i` and `m` constraints and clobbers. Branches to labels already known
are resolved at once (short form when it fits), all others get a
relocation. It shares the encoder and helpers with `vc4-gen.c`.

## vc4-link.c: relocations

Resolves the relocations the backend and assembler emit, with the
relocation numbers of the vc4 toolchain, so objects from TCC and GCC mix:

| Relocation | Where |
|---|---|
| `R_VC4_32` | data words (pointers in tables) |
| `R_VC4_IMM32` | 48-bit `mov rd,#sym` |
| `R_VC4_PCREL27_MUL2` | `bl` (calls) |
| `R_VC4_PCREL23_MUL2` | `b<cc>` to another section or symbol |
| `R_VC4_PCREL27` | 48-bit `ld/st rd,(pc+sym)` (globals) |

The image starts at 0x80000000. For VC4, code sections come first in the
image, so the first object's code lands at `-Ttext` as with a linker
script. The firmware's chain trampoline (`.tramp`) is linked in place and
copied at run time; the firmware gained `__start_X`/`__stop_X` symbols
for that (fat-boot a8bcbe7).

## Changes in TinyCC's generic code

Kept small and, where they change behaviour, limited to VC4 or behind a
define (list in `README-vc4.md`):
- `tccgen.c`: loop rotation (VC4, or any target with
  `-DTCC_LOOP_ROTATE`); the register-variable scan, its leaf test and
  hooks (VC4 only); `tcc.h`: `reg_classes` is not `const` for VC4;
  `__attribute__((section))` on a prototype also applies to the
  definition, as in GCC.
- `tccasm.c`: `.irp`, `.incbin`; `.align N` means 2^N bytes for VC4.
- `tccpp.c`: `#` starts an immediate in VC4 assembly; `tok_macro_top()`;
  `tok_str_tokens()` reads a token string's tokens (loop unrolling).
- `tccelf.c`: `-Wl,-Map=FILE` writes section and symbol addresses.

## The simulator: resim (vc4emul)

Most tests run VC4 code in resim's `vc4emul`, a VPU simulator by Mathias
Gottschlag (2012, MIT) that Julian Brown extended for the vc4 GCC port.
We use our fork [redox-rpi/resim](https://github.com/redox-rpi/resim)
(sources and their status: rpi-open-firmware [sources.md](https://github.com/redox-rpi/rpi-open-firmware/blob/redox-rpi/docs/sources.md)); versions and build
scripts are in [redox-rpi/vc4-toolchain](https://github.com/redox-rpi/vc4-toolchain).
Test programs print through a simulated mini UART. Our fork adds:
- `asr` fixed for negative values and for a shift by 0 (found by the
  csmith test)
- `switch` (GCC jump tables), `bitflip`, `abs`, `mulhd.uu`
- an instruction counter (`VC4EMUL_COUNT`) and a pc histogram
  (`VC4EMUL_PROF`) for speed work
- builds with current g++ and CMake 4

Known gaps: no `ldsb` (so vc4-tcc loads signed bytes with `ldb` plus
`signext`) and no vector instructions. `signext rd,ra,#n` sign-extends
from bit n (GCC's `signext r,7` for `signed char`); resim used n-1 until
[resim#2](https://github.com/redox-rpi/resim/pull/2).
resim runs about 20 M VC4 instructions per second per core.

## Tests (`tests/vc4`)

| Test | What it checks |
|---|---|
| `enc-test.py` (+ `enc-test.c`) | every instruction form against the GNU assembler and disassembler |
| `asm-test.sh` (+ `asm-test.S`) | about 90 instructions and the data directives give the same bytes as `vc4-elf-as` |
| `abi-sim.sh` (+ `abi-test.c`, `abi-main.c`) | the same program on the host and as TCC code in resim must print the same: variadic calls (also from GCC code), 8 arguments, narrow types, div/mod, shifts, switch, loops, recursion, struct return, function pointers, address-taken loop variables, `asr` by 0 |
| `fb-sim.sh` (+ `fb-sim-main.c`) | the firmware's frame buffer pattern and `crc32` (B3s of #13), built by TCC and by GCC `-Os`, in resim must print what a host build prints; `BENCH=1` counts instructions |
| `fat-sim.sh` (+ `fat-sim-main.c`) | the firmware's `fat.c` from TCC reads FAT16 and FAT32 card images in resim; `BENCH=1` counts instructions, `PROF=dir` per function |
| `bootcode-build.sh` | the firmware's whole `bootcode/` from TCC, sizes against GCC; `LINK=tcc` also links it with TCC and checks `linker.ld`'s limits (12 KB stack, trampoline ≤ 2 KB) on the map |
| `bs-sim.sh` | rpi-open-firmware's boot screen (`bootcode/bootscreen.c`, #44) built by TCC and by GCC `-Os`, run in resim with the firmware's own harness (`bootcode/tests/bootscreen-sim-main.c`, the rest by GCC): both must print the same panel results; `BENCH=1` counts instructions (most of them the harness's) |
| `boot-sim.sh` (+ `boot-sim.mmio`) | rpi-open-firmware's bootcode boots in resim, built by GCC and with TCC objects, and must print the same: the monitor build with the GPU monitor's files from TCC (rof #66) runs `v3d`, `v3dpc`, `regs`, `hdmistat`, `bs`, `temp`; the release build, all from TCC, up to its `M1 done` line. resim models no clocks, SDRAM, V3D or HVS: `boot-sim.mmio` fixes the registers the boot needs, other registers toggle 0/~0 so every wait ends, so the outputs are no real chip's, only the same for both compilers |
| `tests2-diff.sh` | TinyCC's own test programs (tests/tests2) in resim, compiled by this build and by a reference build; outputs must match |
| `csmith-diff.sh` | random programs from csmith in the integer subset, host gcc against vc4-tcc in resim, checksums must match; one JSON line per run for the KPIs (tinycc#3) |
| `csmith-reduce.sh` | shrinks a mismatching csmith program with creduce to a small case for an issue |
| `csmith-weekly.sh` | the weekly run (systemd timer on homenodellm, Tuesday 12:00 UTC): 1,000 programs from the newest `main`, line to pi-tests `tcc.jsonl` |

Support files: `sim-crt.S` (start code), `sim-rt.c` (small printf on the
simulated UART), `sim-libc.c` (`memcpy` and friends for all-TCC builds).

On the real Pi, pi-tests rows chain a TCC-built `bootcode.bin` from the
running monitor and compare every reply with the GCC build (rows 347,
349, 358, 371, 383). From WBS 2.15 on, the nightly TCC track does the
same automatically.

## Where things are

| What | Where |
|---|---|
| Code | this repository, branch `main` |
| Decisions, licence | [vc4-decisions.md](vc4-decisions.md); background in rpi-open-firmware [vpu-compiler.md](https://github.com/redox-rpi/rpi-open-firmware/blob/redox-rpi/docs/vpu-compiler.md) |
| Build clone, test images | homenodellm `~/rbc-build/tcc-vc4`, `~/rbc-build/payloads` |
| resim | [redox-rpi/resim](https://github.com/redox-rpi/resim), branch `vc4-tests`; built on homenodellm in `~/rbc-build/tcc-vc4-tools/resim` |
| Toolchain versions, build scripts | [redox-rpi/vc4-toolchain](https://github.com/redox-rpi/vc4-toolchain) (PR #1: `toolchain.lock`, `build.sh`, `test.sh`) |
| GCC toolchain (reference) | homenodellm `~/rbc-build/toolchains/prefix` (vc4-elf-gcc 6.2.1) |
| Pi test reports | redox-rpi/pi-tests `reports/` |
| csmith results | redox-rpi/pi-tests `tcc.jsonl`; programs and logs on homenodellm `~/rbc-build/tcc-csmith-work` |
