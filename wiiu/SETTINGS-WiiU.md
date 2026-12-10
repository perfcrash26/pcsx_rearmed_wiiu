# PCSX ReARMed Upscaled: settings

Saved to `sd:/wiiu/pcsx/settings.txt` (all games) and `gamecfg/<game>.txt` (one game). A game's file wins over
`settings.txt`, which wins over `config.txt`. Changes apply at once unless marked "next start".

| Page: setting (key) | Values (default first) | Effect |
|---|---|---|
| Display: filter (`filter`) | bilinear, nearest, dedither, xbr, xbr_hi, raa | picture scaling; also − + ZR / ZL |
| Display: dithering (`opt.pcsx_rearmed_dithering`) | enabled, disabled, force | PlayStation dither pattern; also − + Y |
| Controls: player 1–4 (`pad1`–`pad4`) | standard, dualshock, analog | controller type |
| Controls: player 1 is (`padmap`) | shared, separate | shared: GamePad and controller 1 together; separate: GamePad alone |
| Controls: multitap (`opt.pcsx_rearmed_multitap`) | core option | players 3 and 4 (next start) |
| Controls: rumble (`rumble`) | on, off | needs the DualShock type |
| Controls: light gun (`gun`) | auto, off, guncon, justifier | auto: known gun games only |
| Controls: swap guns (`gun_swap`) | off, on | swap guns 1 and 2 |
| System: BIOS (`opt.pcsx_rearmed_bios`) | core option | a BIOS from `system/` or the HLE BIOS |
| System: region (`opt.pcsx_rearmed_region`) | core option | NTSC or PAL |
| System: renderer (`gpu`) | unai, peops | unai is faster (next start) |
| Advanced | every core option | by category, with help text |

`config.txt` (optional, `sd:/wiiu/pcsx/config.txt`): one `key=value` per line, `#` for comments. It takes the keys
above plus these. The defaults are the fastest measured; change them only to test a game that misbehaves.

| Key | Values (default first) | Effect |
|---|---|---|
| `opt.<core option>` | value | any core option |
| `analog` | 0, 1 | 1: player 1 is a DualShock |
| `gun_cross` | on, off | Wii Remote crosshairs |
| `gun_bar` | auto, both, tv, gamepad | sensor bars powered in gun games |
| `split` | 1, 0 | unai draws on two threads (cores 2 and 0) |
| `flip` | 3, 0 | 3: delayed flip with catch-up; 0: wait for each flip |
| `snap` | 1, 0 | 1: flips taken on the GPU thread |
| `defer` | 5, number | recompiles per frame before new code is compiled later |
| `gpucopy` | 1, 0 | 0: the CPU copies frames for the display |
| `fsraw` | 1, 0 | 1: disc reads bypass Aroma's file redirection |
| `preload` | 0, 1 | 1: read the whole disc image into RAM at load |
