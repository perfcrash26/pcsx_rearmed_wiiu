# PCSX ReARMed Upscaled: settings

The settings pages and `config.txt`. Installing and controls: [README-WiiU.md](../README-WiiU.md).

**Settings pages** (X in the launcher for all games; HOME menu → "Settings for this game" or "Settings for all
games" in a game). They save to `sd:/wiiu/pcsx/settings.txt` (all games) and `sd:/wiiu/pcsx/gamecfg/<game>.txt`
(one game, shared by its discs). A game's file wins over `settings.txt`, which wins over `config.txt`. Changes
apply at once unless marked "next start".

| Page: setting (file key) | Values (default first) | Effect |
|---|---|---|
| Display: Display filter (`filter`) | bilinear, nearest, dedither, xbr, xbr_hi, raa | how the picture is scaled: smooth, sharp pixels, de-dither, xBR smooth edges, xBR strong edges only, reverse anti-aliasing; also hold − and press ZR / ZL in game |
| Display: Dithering (`opt.pcsx_rearmed_dithering`) | enabled, disabled, force | the PlayStation's dither pattern; disabled removes the grain (gradients may band); also hold − and press Y |
| Controls: Player 1–4 (`pad1` ... `pad4`) | standard, dualshock, analog | controller type; DualShock for games that use the sticks (Ape Escape and others) |
| Controls: Player 1 is (`padmap`) | shared, separate | shared: the GamePad and controller 1 are both player 1, the next controllers players 2–4; separate: the GamePad alone is player 1, controllers 1–3 are players 2–4 |
| Controls: Multitap (`opt.pcsx_rearmed_multitap`) | core option | players 3 and 4, in games that support a multitap (next start or reset) |
| Controls: Rumble (`rumble`) | on, off | DualShock vibration on the GamePad and Pro Controllers; needs the DualShock type |
| Controls: Light gun (`gun`) | auto, off, guncon, justifier | auto: known gun games get light guns; or force a GunCon (Namco) or Justifier (Konami) on ports 1–2 |
| Controls: Swap guns 1 and 2 (`gun_swap`) | off, on | for example to play alone on GamePad touch while a Wii Remote is on |
| System: BIOS (`opt.pcsx_rearmed_bios`) | core option | use a BIOS from `system/` or the built-in HLE BIOS |
| System: Region (`opt.pcsx_rearmed_region`) | core option | NTSC or PAL timing |
| System: Renderer (`gpu`) | unai, peops | unai is faster; P.E.Op.S. is the reference renderer (next start) |
| Advanced | every core option | the core's own options, by category, with their help text |

**`config.txt`** (optional, `sd:/wiiu/pcsx/config.txt`, one `key=value` per line, lines starting with `#` are
comments). It takes the file keys above, plus the ones below. Most are for testing a game that misbehaves; the
defaults are what the benches measured best.

| Key | Values (default first) | Effect |
|---|---|---|
| `opt.<core option>` | value | any core option, e.g. `opt.pcsx_rearmed_dithering=disabled` |
| `analog` | 0, 1 | `1`: player 1 is a DualShock (same as `pad1=dualshock`) |
| `gun_cross` | on, off | the Wii Remote guns' crosshairs |
| `gun_bar` | auto, both, tv, gamepad | the sensor bars powered during gun games (the TV bar and the GamePad's); auto: both, the TV's only while the GamePad is a touch gun next to a Wii Remote |
| `flip` | 3, 0 | 3: delayed flip with catch-up; 0: wait for each flip |
| `snap` | 1, 0 | 1: flips are taken on the GPU thread, so the display always gets the finished frame; 0: on the emulator's thread (may show the previous frame) |
| `defer` | 5, number | after this many recompiles in one frame, new code is interpreted and compiled later, in the audio pacing wait (fewer stutters) |
| `split` | 1, 0 | `1`: the unai renderer draws on two GPU threads (cores 2 and 0), faster in GPU-heavy games; `0`: one GPU thread |
| `gpucopy` | 1, 0 | `0`: frames are copied for the display by the CPU instead of the GPU |
| `fsraw` | 1, 0 | `1`: disc reads below Aroma's file redirection (the Omega Boost freeze fix); `0`: plain reads |
| `preload` | 0, 1 | `1`: the whole disc image is read into RAM when the game loads |
