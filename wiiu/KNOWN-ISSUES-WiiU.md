# PCSX ReARMed Upscaled: known issues

By build, the latest first. See [README-WiiU.md](../README-WiiU.md) for installing and settings, and [BENCHES-WiiU.md](BENCHES-WiiU.md) for speed.

## r26-Exp1

- **Stutter when a game loads new code:** a frame or two takes 20–50 ms while the recompiler translates a large
  batch of new code. Most visible in Omega Boost's launch scenes; it happens at the same moments every time.
- **Tony Hawk's Pro Skater 2** (and other `.ccd`/`.img` images with a `.sub` file) pauses briefly on some disc
  reads: the CD read-ahead doesn't cover that image type.
- **Tekken 3** holds full speed with little to spare: it spends much of each frame waiting for the display in its
  480-line interlaced mode.
- **Omega Boost:** black rectangles were reported once on the station level; not seen since.
- **Light guns** are recognised only for Point Blank and Area 51; other gun games need "Light gun" set on the
  Controls page. The gun needs the sensor bar for the Wii Remote; the app turns it on during gun games.
- **Rumble** plays on the GamePad and Pro Controller only (Classic Controllers have no motor).
- **Button remapping** isn't available yet.
- **Experimental** (not yet tested on a console): Pro and Classic Controllers, players 2–4, rumble, and the
  display filters other than bilinear; see the [build notes](BUILD-NOTES-WiiU.md#experimental).
