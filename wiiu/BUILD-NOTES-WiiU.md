# PCSX ReARMed Upscaled: build notes

By build, the latest first. Speed per game: [BENCHES-WiiU.md](BENCHES-WiiU.md); known issues: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md).

## r26-Exp2 diag (in preparation)

Cleanup before the next experimental build, plus fixes made since r26-Exp1.

- **Split rendering on by default** (`split=1`): unai draws each frame on two GPU threads (cores 2 and 0). A
  textured command that reads the area it draws on (Metal Gear Solid's intro) is now drawn by one thread, which
  fixes the sprites that kept it off.
- **Save states** keep a quantization table the game was writing to the MDEC and a pending OTC DMA interrupt.
- **Fixes:** textured quads drawn as sprites no longer take the rectangle flip; a reset drops a half-written MDEC
  table; UTF-8 game names line up in the launcher; `rumble=1` works in the settings files; the display thread
  redraws menus without delay and shuts the GPU down after a failed start.

- **New name:** PCSX ReARMed Upscaled ("PCSX Upscaled" on the Wii U Menu), with upstream's PCSX icon.
- **One build flag for diagnostics:** `WIIU_DIAG=1` ("Exp# diag" builds) adds the UDP log, test keys, the
  profiler and the benchmark app's hooks. The plain build has none of them (checked on the built program), and
  " diag" in its name marks a diag build.
- **Zero-copy display removed from the app** (`zc`, `zcs`): the copy at the flip has been the default since r26-Exp1.
- **Simpler build:** `platform=wiiu` alone selects the Wii U settings (code area, GPU and CD threads, both
  renderers).
- **Diag builds only:** `xferbatch=1` queues VRAM uploads sent in pieces as one (experimental, off).

## r26-Exp1

The first experimental build for the Wii U: a standalone app instead of a RetroArch core, built to use the Wii
U's three cores and its GPU. Every game tested runs at full speed with sound.

- **Recompiler under Aroma:** Lightrec's code buffer is in the system's code area (the upstream Wii U layout hung
  after a game loaded), and compiles of newly loaded code are spread over several frames (Tekken 3's worst frame
  went from 239 ms to 48 ms).
- **Three cores:** GPU emulation on its own thread (frame drawing can also be split over two cores with `split=1`),
  display output on core 0, CD reads ahead in the background, and audio through the console's audio hardware,
  whose clock paces the emulation. Finished frames go to the GPU without waits.
- **Stability:** Omega Boost's console freeze is fixed (disc reads go below Aroma's file redirection, which could
  spin forever in the middle of a read); the memory barriers between the emulator and its GPU thread work on
  PowerPC; recompiler crashes are fixed (mirrored RAM stores, unmapped addresses, a missing memory handler, a double
  free); quitting no longer hangs.
- **Emulation fixes:** Crash Bandicoot boots with the built-in HLE BIOS (a big-endian bug in its system calls); the
  BIOS cache flush clears the recompiler's stale code; the unai renderer's blending and texture shading are no
  longer a shade too dark, and flipped sprites are drawn flipped; DMA and MDEC timing fixes from the hardware test
  programs; Tekken 3's see-through characters, a strip on the right edge, menu flicker and black lines over the
  Omega Boost title text are fixed.
- **Launcher and HOME menu:** the launcher remembers the last game and lists multi-disc games once; the HOME menu
  has save states (4 slots), change disc, reset and quit; settings pages for one game or all games, including every
  core option.
- **Display:** six 1-pass GLSL display filters (smooth, sharp pixels, de-dither, xBR, xBR strong edges, reverse
  anti-aliasing), switchable in game with − + ZR / ZL; the speed figures were measured with the default (bilinear)
  filter. PlayStation dithering on or off (− + Y).
- **Controllers:** GamePad, Pro Controller and Classic Controller, for up to four players (multitap), rumble, and
  shortcuts with − held.
- **Light guns:** the Wii Remote's pointer or the GamePad's touch screen, for two players; Point Blank (GunCon) and
  Area 51 (Justifier) turn them on by themselves.

### Experimental

In Exp1 but not yet tested on a console (they worked in an emulator):

- **Pro and Classic Controllers**, and players 2–4.
- **Rumble** on the GamePad and Pro Controller.
- **The display filters** other than the default (bilinear).

Tested on a console: the launcher, the HOME menu, save states, the settings pages, the GamePad, the light gun with
a Wii Remote (Point Blank) and with GamePad touch (Area 51), and the speed work on 23 games.
