# PCSX ReARMed Upscaled: how it's fast, and what's next

## Optimizations

What makes the Wii U build fast:

- **The recompiler under Aroma.** Lightrec translates PlayStation MIPS code to PowerPC. Upstream's Wii U memory
  layout hung right after a game loaded under Aroma; the code buffer now lives in the system's code-generation
  area, and the interpreter-only 74% in Tekken 3 became 148% before any other change.
- **Three cores.** The emulated CPU runs on core 1; GPU emulation runs on its own thread on core 2 (about +28%),
  and the unai renderer can split each frame's drawing with core 0 (Tekken 3 +22%, Spyro +20%). The GX2 display
  thread runs on core 0, and CD reads run ahead on a background thread.
- **Frame handoff without waits.** Each flip is copied for the display by the GPU, taken on the GPU thread at its
  place in the command stream, with delayed flips and catch-up: +7–19% depending on the game, and the display
  always gets the finished frame.
- **Audio paces the emulation.** Sound goes out through the console's AX audio hardware (about 0.4% CPU), and its
  clock paces the emulation, so there are no dropouts at full speed.
- **Fewer stutters from new code.** When a game loads a lot of new code at once, compiles beyond a per-frame limit
  are interpreted and compiled later, in the time the audio pacing would otherwise wait: Tekken 3's worst frame
  went from 239 ms to 48 ms.
- **Disc reads below Aroma's file layer.** Game files are read below Aroma's file redirection, which could spin
  forever in the middle of a read and freeze the console (Omega Boost froze in 8 of 8 runs before this change).

Overall, from the first working build to all changes on (uncapped, on the console, one gameplay scene per game):
Tekken 3 148% → 228%, Spyro 287% → 535%, Gran Turismo 2 274% → 379%, Final Fantasy VII 384% → 495%. The
[benches](BENCHES-WiiU.md) run longer paths that include loading and menus, so their numbers are lower.

## Future work

1. **Stutter from new code** — a time budget per frame for recompiles instead of a count, so a few large blocks
   can't take 20–50 ms in one frame (Omega Boost's launch scenes).
2. **CD read-ahead for `.ccd`/`.img` images with subchannel data** (Tony Hawk's Pro Skater 2's pauses).
3. **Tekken 3's display waits** in its 480-line interlaced mode.
4. **Features** — button remapping, fast-forward, a higher internal resolution, more gun games.
