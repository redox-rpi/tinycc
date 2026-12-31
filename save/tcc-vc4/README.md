# Saved helper scripts and experiment patches (TinyCC VC4)

Work files of the VC4 backend optimisation work (#13, #14, #16, #40), kept
here when the build host was freed. Not part of the build or the CI; paths
assume the vc4-elf toolchain under `~/rbc-build/toolchains/prefix` and
worktrees under `~/rpi-project/tcc-vc4/opt/` as they were.

## scripts/

| file | what |
|---|---|
| bench.sh | build vc4-tcc and run B1 (bootcode sizes per function), B4, B3s, abi-sim and fat-sim in one go |
| check1.sh | one program through vc4-tcc in resim against host gcc (one csmith seed) |
| dis.sh | vc4-tcc disassembly of one function of the fat-boot bootcode |
| csmith-ll.sh, csmith-reduce-ll.sh | csmith difference test and creduce step with `long long` in the subset |
| og-measure.sh | sizes and instruction counts for one compiler setting (the -O2/-Os goal work, #14) |
| fsz.sh, sweep.sh | function sizes and the threshold sweep for the inlining experiment (branch save/tcc-vc4/vc4-inline2) |
| hist.py | instruction-kind histogram of objects (TCC against GCC, #13) |
| cse.py | estimate of redundant 32-bit constant loads |
| xj.py | estimate of what crossjumping (equal code tails) would save |
| prof.py | per-function profile from `VC4EMUL_PROF` output |
| layout.py | hot-loop positions per measured layout against the Pi times (#40) |
| lb/ | loopbench: every loop timed at every even offset (#40) |

## patches/

| file | applies to | what |
|---|---|---|
| resim-vc4emul-edges.diff | redox-rpi/resim 17c3620 | `VC4EMUL_PROF` also prints the targets of taken jumps ("edge" lines) |
| rof-bootcode-align32.diff | rpi-open-firmware 54c0aac | font and boot-screen text 32-byte aligned, HDMI log off (bs timing diagnosis, #14) |
| rof-hdmi-nolog.diff | rpi-open-firmware 54c0aac | HDMI log off only (same diagnosis) |
