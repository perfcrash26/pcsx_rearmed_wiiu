# PCSX ReARMed Upscaled

A native Wii U build of **PCSX ReARMed**, aiming for upscaled resolution at full speed.

NOTICE DO NOT REMOVE:  There are NO plans to ship a "release".  While this experimental build includes solid full speed gameplay, has rich features and fixes many platform issues, it is primarily a test bed for driving performance, stability and usability enhancements to a whole suite of WiiU emulators.

This project only exists because of the work of the PCSX ReARMed developers and everyone before them, the Wii U
RetroArch ports, the wut toolchain and the Wii U homebrew community.

**Version r26-Exp2 diag** (in preparation; based on PCSX ReARMed r26 + upstream master 017d2fef, 2026-12-07).

See: AI / Claude Disclosure below

## Status as of r26-Exp2 diag

Every game tested runs at full speed with sound, at native resolution, with split rendering on (two GPU threads).
Upscaling is not built yet. See [benches](wiiu/BENCHES-WiiU.md).

See also:

- [Known issues](wiiu/KNOWN-ISSUES-WiiU.md)
- [Build notes](wiiu/BUILD-NOTES-WiiU.md)
- [Benches](wiiu/BENCHES-WiiU.md)

## Installing

Requires a Wii U running the Aroma homebrew environment and your own games. A PlayStation BIOS is optional.

1. Copy `pcsx_player.wuhb` to `sd:/wiiu/apps/pcsx_player/`.
2. Put your games in `sd:/wiiu/pcsx/games/`: `.cue` with its `.bin`, `.chd`, `.pbp`, `.iso`, `.ccd`, `.m3u` or
   `.exe`. One folder per game is fine (one level deep).
3. Optional: put a BIOS (`scph*.bin`) in `sd:/wiiu/pcsx/system/`. Without one, the built-in HLE BIOS is used.
4. Launch **PCSX Upscaled** from the Wii U Menu and pick a game.

Files under `sd:/wiiu/pcsx/` (the app creates all but the first two):

| Path | Contents |
|---|---|
| `games/` | your games |
| `system/` | an optional BIOS |
| `saves/<SERIAL>_1.mcd` | memory cards, one per game |
| `saves/<game>.state` ... | save states, 4 slots per game |
| `settings.txt`, `gamecfg/<game>.txt`, `last.txt` | settings, written by the menus |
| `config.txt` | optional, written by you ([settings](wiiu/SETTINGS-WiiU.md)) |

## Settings

X in the launcher: settings for all games. HOME in a game: settings for this game or all games. Most changes apply
at once.

| Page | Settings |
|---|---|
| Display | filter (bilinear, nearest, de-dither, xBR, xBR strong edges, reverse anti-aliasing), dithering |
| Controls | controller type per player, who is player 1, multitap, rumble, light gun |
| System | BIOS, region, renderer (unai or P.E.Op.S.) |
| Advanced | every core option, by category |

Every setting and the `config.txt` keys: [SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md).

## Controls

| PlayStation | Wii U |
|---|---|
| D-pad | D-pad |
| Cross Circle Square Triangle | B A Y X |
| L1 R1 / L2 R2 | L R / ZL ZR |
| Start / Select | + / − |
| Sticks, L3 / R3 | sticks, stick clicks (DualShock type) |

The same on the GamePad, Pro Controller and Classic Controller, for up to four players (3 and 4 through the
multitap). In the launcher: Up/Down choose, L/R a page, A play, X settings, HOME quit.

In a game:

| Action | Buttons |
|---|---|
| HOME menu (resume, save/load state, change disc, settings, reset, quit) | HOME |
| Save / load state | hold − and press L / R |
| Next / previous filter | hold − and press ZR / ZL |
| Dithering on/off | hold − and press Y |
| Quit to the Wii U Menu | hold − and + for a second |

Player 1 is the GamePad and the first controller together; the Controls page can make the GamePad player 1 alone.
Analog games (Ape Escape) need the DualShock type.

**Light guns:** Point Blank and Area 51 turn them on by themselves; other gun games need "Light gun" on the
Controls page. Wii Remote: the pointer aims (sensor bar needed), B shoots, A and 1 are the gun's buttons, a shot
off the picture reloads. GamePad: tap the picture to shoot, beside it or D-pad left to reload. Two players: two
Wii Remotes, or a Wii Remote and the GamePad.

## Building for Wii U

See [BUILDING-WiiU.md](wiiu/BUILDING-WiiU.md).

## Credits

- **PCSX ReARMed** — notaz (Gražvydas Ignotas) and the PCSX ReARMed contributors.
- **PCSX, PCSX-df, PCSX-Revolution and PCSX Reloaded**, which PCSX ReARMed is built on, and their authors.
- **Lightrec** — Paul Cercueil, the MIPS-to-PowerPC recompiler, with **GNU Lightning** below it.
- **unai GPU** (PCSX4ALL) — Unai, senquack and contributors; the **P.E.Op.S.** GPU and SPU authors.
- **libretro** — the libretro API and libretro-common.
- **Beetle PSX** (Mednafen) — the reference used to check emulation fixes.
- **xBR** shaders — Hyllian; **reverse anti-aliasing** — Christoph Feck, shader by Hyllian.
- **CafeGLSL** — Exzap; compiles the GX2 shaders.
- **Roboto font** — The Roboto Project Authors (SIL Open Font License).
- **wut** (Wii U toolchain & library) — the devkitPro / wut team.
- **Aroma** and the Wii U homebrew community.
- **Wii U build & optimizations** — perfcrash26, with Claude (see below).

Licences and notices: `THIRD-PARTY-NOTICES.txt` next to the app in each download (made from `wiiu/licenses/`).
PCSX ReARMed and this build are under the GNU General Public License, version 2 (`COPYING`). This is an independent
build, not supported by the PCSX ReARMed project: see the disclaimer in [README.md](README.md).

## AI / Claude Disclosure

This Wii U build — the threading and multi-core layout, the recompiler fixes, the GX2 display and filters, the AX
audio, the emulation fixes, the launcher and menus, and the build and test tooling — was developed by perfcrash26
working with **Claude (Anthropic's AI coding assistant, via Claude Code)**. Claude wrote and edited the code, ran
the build-and-test cycles, and analyzed the profiling data; every change was directed and reviewed, and tested in
an emulator and on real hardware (see [known issues](wiiu/KNOWN-ISSUES-WiiU.md) for what is not yet tested on a
console). The PCSX ReARMed emulator is the work of its developers (see Credits).
