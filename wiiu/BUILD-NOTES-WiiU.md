# PCSX ReARMed Upscaled: build notes

Latest first. Speeds: [BENCHES-WiiU.md](BENCHES-WiiU.md). Issues: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md).

## r26-Exp2 (in preparation; current: Exp2 diag)

- Name: PCSX ReARMed Upscaled, with upstream's PCSX icon.
- Based on upstream master 017d2fef (2026-12-07): CD-ROM seek and reset fixes, PBP fixes, save states keep a memory
  block at address 0, 1x1 textured sprites.
- Split rendering on by default: unai draws each frame on two threads (cores 2 and 0); console-verified (23-game
  battery, Metal Gear Solid at 60 fps).
- Metal Gear Solid's intro sprites drawn right with split rendering.
- Save states keep a half-written MDEC table and a pending OTC DMA interrupt.
- Quads drawn as sprites ignore the rectangle flip.
- Reset drops a half-written MDEC table.
- UTF-8 game names line up in the launcher.
- `rumble=1` works in settings files.
- Display-thread fixes (redraw wait, cursor buffers, shutdown).
- Zero-copy display (`zc`, `zcs`) removed; the copy at the flip has been the default since Exp1.
- One build flag, `WIIU_DIAG`, for logging, profiling and test hooks; the plain build has none of them.
- Source split into smaller files (player, overlays, settings, split rendering); no behaviour change.

## r26-Exp1

First build: a standalone Aroma app, not a RetroArch core.

- Lightrec recompiler under Aroma: code buffer in the system's code area; new code compiled over several frames.
- Three cores: emulation on core 1, GPU emulation on core 2, display on core 0, CD read-ahead in the background,
  AX audio pacing the emulation.
- Omega Boost freeze fixed: disc reads bypass Aroma's file redirection.
- PowerPC memory barriers for the GPU thread; recompiler crash fixes; no hang on quit.
- Emulation fixes: Crash Bandicoot boots on the HLE BIOS; BIOS cache flush clears stale recompiled code; unai
  blending and texture shading, flipped sprites; DMA and MDEC timing; Tekken 3 see-through characters.
- Launcher, HOME menu, save states, multi-disc sets, per-game settings, every core option.
- Six display filters, switchable in game; dithering on or off.
- GamePad, Pro and Classic Controllers, up to four players, rumble.
- Light guns: Wii Remote pointer or GamePad touch, two players.
