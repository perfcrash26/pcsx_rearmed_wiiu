# PCSX ReARMed Upscaled: building

You need Docker. From the repo root:

```
git submodule update --init
docker build -t pcsx-wiiu wiiu
docker run --rm -v "$PWD":/src pcsx-wiiu wiiu/build-wiiu.sh
```

Output in `wiiu/dist/`: `pcsx_player.wuhb`, `COPYING`, `THIRD-PARTY-NOTICES.txt`, `SHA256SUMS`.

Add `-e DIAG=1` for the diag build (`WIIU_DIAG=1`): UDP log, test keys, profiler and the benchmark app
(`frontend/wiiu_bench`). Its tile name ends in " diag". The plain build has none of these.

Objects go to `obj/libretro-wiiu/` (plain) and `obj/libretro-wiiu-diag/` (diag), so switching between the two never
mixes objects. `make -f Makefile.libretro platform=wiiu` sets the Wii U options: `NEED_SYSCONF=1`, `WIIU_CODEGEN=1` (recompiler
code buffer in the system's code area), `USE_ASYNC_GPU=1`, `USE_ASYNC_CDROM=1`, `BUILTIN_GPU=dual` (unai and
P.E.Op.S.).

| Path | Contents |
|---|---|
| `frontend/wiiu_player/` | the app: launcher, menus, input, light guns; `icon.png` from `make_icon.py` |
| `frontend/wiiu_common/` | GX2 display and filters, AX audio, disc reads; `common.mk` has the flags and `VERSION` |
| `frontend/wiiu_bench/` | the benchmark app (diag builds only) |
| `libpcsxcore/lightrec/*_wiiu.c`, `deps/lightrec` | the recompiler's Wii U memory map and code buffer |
| `wiiu/` | Dockerfile (devkitPPC image, pinned), `build-wiiu.sh`, `make-notices.sh`, `licenses/`, these docs |

The shaders are checked in compiled (`frontend/wiiu_common/filters_gsh.c`). After editing `blit.vert` or a
`.frag`, run `filters/build.sh /path/to/glslcompiler` (CafeGLSL) in `frontend/wiiu_common`.
