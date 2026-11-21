# PCSX ReARMed Upscaled: building

You need Docker. From the repo root:

```
git submodule update --init
docker build -t pcsx-wiiu wiiu
docker run --rm -v "$PWD":/src pcsx-wiiu wiiu/build-wiiu.sh
```

`DIAG=1` (`docker run --rm -e DIAG=1 ...`) makes the "diag" build used for testing: `WIIU_DIAG=1` adds the UDP log,
the test keys, the profiler and the hooks of the benchmark app (`frontend/wiiu_bench`, diag builds only), and the
app is named "PCSX ReARMed Upscaled diag". The plain build has none of that.

`wiiu/Dockerfile` is devkitPro's devkitPPC image, pinned to the version this build was made with (devkitPPC, wut,
and `wuhbtool`). `wiiu/build-wiiu.sh` builds the emulator core as a static library
(`pcsx_rearmed_libretro_wiiu.a`), then the app, `frontend/wiiu_player/pcsx_player.rpx`, which `wuhbtool` packs as
`pcsx_player.wuhb`. It also collects the files to publish in `wiiu/dist/`: the `.wuhb`, `COPYING`,
`THIRD-PARTY-NOTICES.txt` (written by `wiiu/make-notices.sh` from `wiiu/licenses/` and the libraries' own license
files) and `SHA256SUMS`. Install the `.wuhb` as described in [Installing](../README-WiiU.md#installing).

`frontend/wiiu_player/icon.png` is the Wii U Menu tile icon (128x128): upstream's PCSX icon
(`frontend/pandora/pcsx.png`) doubled and centred, made by `frontend/wiiu_player/make_icon.py`.

`make -f Makefile.libretro platform=wiiu` sets the core options the Wii U needs:

| Option | Effect |
|---|---|
| `NEED_SYSCONF=1` | a `sysconf()` for the recompiler, which newlib on the Wii U lacks (required) |
| `WIIU_CODEGEN=1` | the recompiler's code buffer in the system's code area (required on Aroma) |
| `USE_ASYNC_GPU=1` | GPU emulation on its own thread |
| `USE_ASYNC_CDROM=1` | CD read-ahead on a background thread |
| `BUILTIN_GPU=dual` | both renderers, unai and P.E.Op.S., chosen in the settings |
| `WIIU_DIAG=1` | (not set by default) the diag build: logging, profiling, test hooks |

Source layout:

- `frontend/wiiu_player/`: the app (launcher, menus, input, light guns).
- `frontend/wiiu_common/`: GX2 display and filters, AX audio, disc reads; `common.mk` holds the build flags and
  the version string (`VERSION`, shown in the launcher). `present_gx2_diag.c` is the display's diag-only part.
- `frontend/wiiu_bench/`: the benchmark app (diag builds only).
- `libpcsxcore/lightrec/mem_wiiu.c` and `deps/lightrec`: the recompiler's Wii U memory map and the Lightrec copy
  with the Wii U build's changes.

The shaders are checked in compiled (`frontend/wiiu_common/filters_gsh.c`). After editing `blit.vert` or a
`.frag`, rebuild it with `filters/build.sh /path/to/glslcompiler` (CafeGLSL), run in `frontend/wiiu_common`.
