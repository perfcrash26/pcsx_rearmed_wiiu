# PCSX ReARMed Upscaled: design

The Wii U has three PowerPC 750 cores at 1.24 GHz and a GX2 GPU, and no SIMD. PCSX ReARMed already ran there as a
RetroArch core on one core. This build recompiles under Aroma, spreads the work over all three cores, and shows
frames through GX2.

## Layout

| Core | Work |
|---|---|
| 1 | emulation: Lightrec-compiled MIPS, GTE, SPU, timers, DMA; CD reads run ahead on a background thread |
| 2 | GPU emulation: unai draws the command lists into VRAM (the even lines with split rendering) |
| 0 | display: GX2 thread; the odd lines of each frame with split rendering |

## Optimizations

| Area | What | Gain |
|---|---|---|
| Recompiler | Lightrec code buffer in the system's code area (upstream's layout hung under Aroma) | Tekken 3 74% → 148% |
| GPU thread | GPU emulation off the emulation core | about +28% |
| Split rendering | each frame drawn by two threads, odd and even lines | Tekken 3 +22%, Spyro +20% |
| Frame handoff | flips taken on the GPU thread, copied by the GPU, delayed with catch-up | +7–19% |
| Audio | AX hardware, its clock paces the emulation | 0.4% CPU, no dropouts |
| Deferred compiles | past a per-frame limit, new code is interpreted and compiled in the pacing wait | Tekken 3 worst frame 239 → 48 ms |
| Disc reads | below Aroma's file redirection, which could spin forever | Omega Boost freeze fixed |

Overall, first working build to Exp1 (uncapped, one gameplay scene): Tekken 3 148% → 228%, Spyro 287% → 535%,
Gran Turismo 2 274% → 379%, Final Fantasy VII 384% → 495%.

## Next

1. Upscaling: 2x in 240-line modes, 1.5x in 480-line modes. Upstream's enhanced renderer (gpu_neon) is
   little-endian only and needs byte-order work first; since 017d2fef it can enhance the width alone (2x the
   pixels, not 4x). The other route is a GX2 renderer.
2. Recompile time budget per frame, instead of a count (Omega Boost's launch stutter).
3. CD read-ahead for `.ccd`/`.img` images with subchannel data.
4. Button remapping, fast-forward, more gun games.
