# TinyCC VC4: decisions and licence

Why this fork exists, what was decided and what we learned on the way.
The parts of the backend: [vc4-components.md](vc4-components.md). What each
further optimisation would gain: [vc4-optimisations.md](vc4-optimisations.md). Build
commands and numbers: [`README-vc4.md`](../README-vc4.md). Background and
the alternatives that were considered (LLVM, a newer GCC): rpi-open-firmware
[vpu-compiler.md](https://github.com/redox-rpi/rpi-open-firmware/blob/redox-rpi/docs/vpu-compiler.md).
Open work is tracked in this repository's issues.

## Goal

One small compiler that builds the VPU part of the open Pi firmware
(rpi-open-firmware `bootcode/`), first on the build host and later on the
Pi under Redox, where TinyCC already runs (redox-rpi experiment `tcc`).
It is an investment in our own, independent toolchain: the firmware is
built with GCC 6.2.1, and vc4-tcc is tested next to it.

Targets and switching (draft, maintainer 2026-11-17):
- The firmware stays on GCC as long as vc4-tcc is not at least as good.
- The targets in [#13](https://github.com/redox-rpi/tinycc/issues/13)
  (REQ-TCCVC-3: B1–B4 against GCC `-Os`/`-O2`) are an intermediate goal.
  They set the order of the work; they are not a plan to switch.
- Once vc4-tcc is better than GCC, at least under some conditions,
  shipping the firmware built with vc4-tcc can be considered, possibly
  only for those conditions. That is the maintainer's decision, by RFC.
- What will run on the VPU is still open (the BCM2837 has two VPU cores),
  so the benchmarks follow the real VPU workloads as they appear. Optimisation work
  ([#16](https://github.com/redox-rpi/tinycc/issues/16)) keeps the use of
  both cores in mind.

The KPIs ([#8](https://github.com/redox-rpi/tinycc/issues/8)) track size
and speed against GCC; the targets are in #13.

## Decisions

| Topic | Decision |
|---|---|
| Where | This repository, a real fork of TinyCC `mob`, not a folder in the firmware repository. The firmware build points at a fixed commit (pinned in [redox-rpi/vc4-toolchain](https://github.com/redox-rpi/vc4-toolchain)). |
| Branches | `mob` is upstream, unchanged; `main` is our fork. Changes reach `main` by PR, reviewed by the coordinator or Quality and merged by the maintainer. Docs go straight to `main`. |
| Upstream | Upstream `mob` (repo.or.cz) is merged into `main` every week: the `upstream-sync` workflow (Monday 06:00 UTC, or by hand) test-merges it, runs the `vc4` workflow's tests on the result and offers it as a PR "upstream sync YYYY-Www (no squash)" on branch `upstream-sync/YYYY-Www`; a conflict becomes an issue. It never merges; the maintainer merges with a merge commit (the title says "no squash"; a squash would drop upstream's commits and the next sync would merge them again), so upstream's commits keep their hashes. It also keeps this repository's `mob` equal to upstream. The aarch64 TCC-on-Redox track uses the same fork, so arm64 changes are flagged in the PR. |
| Redox patches | The four patches of the redox-rpi `tcc` experiment move into this fork later, as a separate step. |
| Generic code | Changes outside the VC4 files stay small and, where they change behaviour, limited to VC4 or behind a define (`TCC_LOOP_ROTATE`); `README-vc4.md` lists them. |
| Objects | ELF `EM_VIDEOCORE3` (137) with RELA relocations and the relocation numbers of the vc4 binutils, so TCC and GCC objects link together with either linker. |
| ABI | As GCC's VC4 port, so code from both compilers calls each other: arguments in r0–r5 and then the stack (also for variadic functions), result in r0 (r0:r1), structs returned through a hidden pointer in r0, r6–r23 saved by the callee, `sp` r25, `lr` r26. |
| Tests | Every instruction form against the GNU assembler and disassembler; programs in a simulator (resim) against host gcc; the firmware's own code (FAT, whole bootcode) in the simulator and on the Pi; weekly csmith programs. |
| Code placement | vc4-tcc places tight loops (innermost, at most 32 bytes, no call, no access to a fixed address) in the VPU's 32-byte fetch blocks by shifting a function by 2–30 bytes only when one of its tight loops is slow where it is: an instruction that starts in the block after the head's block, or a head at offset 30. A function that moves also gets a loop end at a block end where it can ([#41](https://github.com/redox-rpi/tinycc/pull/41), rule TG in [#47](https://github.com/redox-rpi/tinycc/pull/47), research in [#40](https://github.com/redox-rpi/tinycc/issues/40)). On the Pi the same machine code can differ in speed by more than 10 % depending only on its placement; resim counts instructions and does not show it. Only objects with such a loop get 32-byte alignment (+0.2 KB on the release-0.1 bootcode). Speed comparisons on the Pi between builds that differ in size need a placement check (the same objects shifted by a few bytes). Since #14 placement is off for `-Os` and `-O2` (`-DVC4_LOOP_PLACEMENT=1` builds it in): in Tests 1385 and 1387 the build without it was as fast in `fb` and `fl` and 0.7 % faster in `bs`. A placement-sensitive loop (`crc32`) can still land badly in a later build; the placement check above stays necessary. |

## Licence

LGPL-2.1-or-later, as TinyCC upstream, so the backend could go upstream
and `libtcc1` stays LGPL.

The VC4 instruction encoding is our own work. It is checked against the
GNU assembler and disassembler (`vc4-elf-as`, `vc4-elf-objdump`, GPLv3+),
used only as black boxes: `tests/vc4/enc-test.py` assembles and
disassembles every form the backend emits and compares the bytes. No
tables or code were taken from binutils. While the field layouts were
worked out, parts of the binutils CGEN description (`cpu/vc4.cpu`) were
also read; nothing was copied, and the black-box test verifies every
encoding.

The simulator, [redox-rpi/resim](https://github.com/redox-rpi/resim), is a
separate MIT project used only for testing.

## What we learned

About the VPU and its toolchain:
- `vc4-elf-as` encodes `ld rX,(rY-n)` (negative offset) as a PC-relative
  load, a binutils bug. GCC avoids negative offsets; vc4-tcc's encoder
  writes the correct 32-bit form.
- Variadic calls use the normal convention in GCC's port (r0–r5, then the
  stack), so calls between TCC and GCC `printf` work.
- `vc4-elf-ld` rejects TinyCC's `.eh_frame`; it is off for VC4, as for ARM.
- `vc4-elf-ld` takes the RELA addend and ignores the data word, so data
  relocations must carry their offset in the addend ([#6](https://github.com/redox-rpi/tinycc/issues/6)).
- The firmware's SD code uses one vector instruction, `v16mov -,imm REPn`,
  as a delay. vc4-tcc's assembler knows only this form: `v16mov`/`v32mov`
  to `-` (discard) with an immediate 0..63 and an optional `REP2`..`REP64`
  in upper case, as `vc4-elf-as` accepts. Without REP it is 48 bits
  (`f400`/`f600`, `e038`, `0400|imm`), with REP 80 bits (`fc00|log2(n)`,
  same middle, then `03c0 0000`). `vc4-elf-as` puts immediates from 64 up
  in a wider field; vc4-tcc rejects them. No other vector instructions,
  and the simulator has none.
- TinyCC has no linker scripts. The firmware's chain trampoline is linked
  where it is stored and copied at run time, with `__start_X`/`__stop_X`
  symbols (rpi-open-firmware fat-boot a8bcbe7); `-Wl,-Map=FILE` lets the
  build check `linker.ld`'s limits.

About the simulator:
- resim's `asr` was wrong for negative values and for a shift by 0, and
  `switch`, `bitflip` and `abs` were missing; fixed in redox-rpi/resim.
- resim's `signext rd,ra,#n` sign-extended from bit n-1; the hardware
  and GCC use bit n (`signext r,7` for `signed char`, `signext r,0` for
  `-(x & 1)`). GCC's `crc32` was wrong in resim too. Fixed in
  [resim#2](https://github.com/redox-rpi/resim/pull/2).
- resim has no `ldsb`, so vc4-tcc loads signed bytes with `ldb` plus
  `signext`. GCC uses `ldsb`, so it is safe on the Pi; going back to it
  saves 2 bytes per load once the simulator has it.
- `stm r6-r7,lr` puts lr at the top in resim (the order is not
  documented). Normal functions only pair `stm` with `ldm`, so the order
  does not matter; variadic functions save r6, r7 and lr one by one.

About code placement (pi-tests Tests 1204–1215, 1354, 1355, details in [#40](https://github.com/redox-rpi/tinycc/issues/40)):
- vc4-tcc with register allocation ([#38](https://github.com/redox-rpi/tinycc/pull/38)) ran `fb` 13 % and `fl` 2 % slower than main on the Pi 3B+, with the same instruction counts in resim. The hot code was the same instruction for instruction; only its addresses differed. Shifted by 12 bytes, the same build equals main.
- Almost all of it is `crc32`'s 22-byte inner loop. Moving only that function reproduces the whole spread in `fb` 1080p: 3.11 s when the loop ends exactly at a block end, 3.16–3.21 s with its head at 0x02–0x0e, 3.31 s at 0x12–0x1a, 3.51 s at 0x1e. `fl` shows the same steps more weakly.
- `memset`'s 16-byte loop is 19 % slower with its head at 0x1e and equal elsewhere. `memcpy` is bound by memory and does not change with placement. Moving the pixel code of `fb` changes it by at most 0.05 s.
- Rules tried: keeping heads off block boundaries, or loop instructions from straddling one, was not enough; "head in the first half" for all innermost loops cost 964 bytes. Rule TE (only tight loops, always aiming at a block end) cost 528 bytes and was never slower than the best measured layout.
- Test 1354 timed single loops of 6–30 bytes, `crc32` and `memset` at all 16 offsets of a block, from L2 like the bootcode. A short loop loses a cycle per iteration when one of its instructions starts in the next block, and two with its head at 0x1e. Straddling a boundary alone costs nothing. A 30-byte loop is flat. Ending at a block end gains another 1–2 % in `crc32`.
- Rule TG moves only functions with such a slow loop and then prefers a block-end placement. On the release-0.1 bootcode it costs 192 bytes instead of TE's 352. In Test 1355 it equals TE in `fl`, `fb`, `memset` and `memcpy`; without a rule, `fl` is 0.07 s and `fb` 1080p 0.15 s slower.

About speed: TinyCC emits code while it parses and has no optimiser. Most
of the gap to GCC came from every variable living in the frame and three
jumps per loop iteration. Loop rotation, register variables (a token scan
before each function) and a few peepholes brought the firmware's 3 MB
file load on the Pi from 2.56× to 1.14× GCC's time (pi-tests rows 371 and
383); the rest is mostly GCC folding two pointers into one index.
