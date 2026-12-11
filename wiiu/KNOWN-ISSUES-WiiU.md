# PCSX ReARMed Upscaled: known issues

Latest first.

## r26-Exp2

- **Not yet tested on a console:** save and load state in this build (they work in Cemu, and worked on the
  console in r26-Exp1).
- The r26-Exp1 issues below still apply, except where the build notes say fixed.

## r26-Exp1

- **No upscaling yet:** native resolution only.
- **Stutter when a game loads new code:** a frame or two takes 20–50 ms while the recompiler catches up. Most
  visible in Omega Boost's launch scenes.
- **Tony Hawk's Pro Skater 2** (`.ccd`/`.img` with `.sub`): brief pauses on some disc reads.
- **Tekken 3:** full speed with little to spare in its 480-line mode.
- **Omega Boost:** black rectangles reported once on the station level; not seen since.
- **Light guns** are turned on automatically only for Point Blank and Area 51.
- **Rumble:** GamePad and Pro Controller only.
- **No button remapping.**
- **Not yet tested on a console:** Pro and Classic Controllers, players 2–4, rumble, filters other than bilinear.
  All work in Cemu.
