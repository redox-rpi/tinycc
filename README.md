# tinycc: redox-rpi fork

This is the [redox-rpi](https://github.com/redox-rpi/redox-rpi) fork of
[TinyCC](https://repo.or.cz/tinycc.git) (TCC), the small C compiler,
assembler and linker. redox-rpi ports Redox OS to the Raspberry Pi.

We use TCC for two things:

- **TCC on Redox on the Pi.** TCC runs on Redox on the Pi and compiles C
  programs on the Pi itself. It is available as the package `tcc`
  (`pkg install tcc`); topic page:
  [tcc.md](https://github.com/redox-rpi/redox-rpi/blob/main/docs/topics/tcc.md).
- **A VideoCore IV (VPU) backend**, so that our own open Pi firmware
  ([rpi-open-firmware](https://github.com/redox-rpi/rpi-open-firmware)) can
  be built with TCC instead of the old VC4 GCC, in the end on the Pi
  itself. The backend is described in [README-vc4.md](README-vc4.md);
  decisions and parts in [docs/](docs/). Background and alternatives:
  [vpu-compiler.md](https://github.com/redox-rpi/rpi-open-firmware/blob/redox-rpi/docs/vpu-compiler.md).

## Licence

TinyCC's licence: the GNU Lesser General Public License, version 2.1
([COPYING](COPYING)). Our changes are under the same licence, so they could
go upstream. The VC4 instruction encoding is written by us from public
documentation and checked against the output of the VC4 GNU assembler; no
tables or code are taken from GNU binutils (GPLv3).

## Branches

| Branch | What |
|---|---|
| `mob` | TinyCC upstream `mob`, unchanged |
| `main` | our fork: upstream plus the VC4 backend and this README; work branches merge here |
| `upstream-sync/*` | weekly merge of upstream `mob` into `main`, as a pull request |

Upstream's own README is [README](README).
