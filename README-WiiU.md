# PCSX ReARMed Upscaled

A native Wii U build of **PCSX ReARMed** targeting upscaled (higher than native) resolution at full speed.

NOTICE DO NOT REMOVE:  There are NO plans to ship a "release".  While this experimental build includes solid full speed gameplay, has rich features and fixes many platform issues, it is primarily a test bed for driving performance, stability and usability enhancements to a whole suite of WiiU emulators.

This project only exists because of the work of the PCSX ReARMed developers and everyone before them, including the Wii U homebrew developers behind the Wii U RetroArch ports, the wut toolchain and so much more.

**Version r26-Exp2 diag** (in preparation; the previous experimental build is r26-Exp1. Based on PCSX ReARMed r26, master
of 2026-11-02)

See: AI / Claude Disclosure below

## Status as of r26-Exp1

- **Target:** every game at upscaled full speed, with 240-line modes at 2x and 480-line modes at 1.5x.

### Done

- 6/23 bench games have the speed for the target
- Every game tested runs at full speed (1x), with sound, using all three CPU cores.
- The Lightrec recompiler works under Aroma, with fewer stutters when new code loads.
- Fixes to the renderer, the HLE BIOS, DMA and MDEC (Crash Bandicoot boots without a BIOS).
- A launcher, an in-game HOME menu, save states, multi-disc sets, up to four players and light guns.
- Six 1-pass GLSL display filters, switchable in game.

### Planned next

- Split rendering (two GPU cores) on by default, with the Metal Gear Solid fix.
- A 2x renderer: 2x in 240-line modes, 1.5x in 480-line modes.
- GX2 hardware rendering study (the GPU draws instead of the CPU).
- A cheaper frame copy at each flip (fighting games).
- Faster recompiled code for the CPU-bound racing games.
- Batched VRAM uploads (Castlevania: SotN +20%).

See also:

- [Known issues](wiiu/KNOWN-ISSUES-WiiU.md)
- [Build notes](wiiu/BUILD-NOTES-WiiU.md)
- [Benches](wiiu/BENCHES-WiiU.md)

## Installing

Requires a Wii U running the Aroma homebrew environment.

1. Copy `pcsx_player.wuhb` to `sd:/wiiu/apps/pcsx_player/`.
2. Put your games in `sd:/wiiu/pcsx/games/`, directly or one folder deep, for example
   `sd:/wiiu/pcsx/games/Spyro the Dragon (USA)/Spyro the Dragon (USA).cue` with its `.bin` beside it.
   `.cue`, `.chd`, `.pbp`, `.iso`, `.ccd`, `.m3u` and `.exe` files are listed.
3. Optional: put a PlayStation BIOS (`scph*.bin`) in `sd:/wiiu/pcsx/system/`. Without one, the built-in HLE BIOS
   is used.
4. Launch **PCSX ReARMed Upscaled** from the Wii U Menu and pick a game.

Files under `sd:/wiiu/pcsx/`:

| Path | Contents |
|---|---|
| `games/` | your games (one folder level) |
| `system/` | an optional BIOS, `scph*.bin` (you provide it) |
| `saves/<SERIAL>_1.mcd` | memory cards, one per game serial; written as the game saves |
| `saves/<game>.state` ... | save states, 4 slots per game |
| `settings.txt` | the settings pages' choices for all games |
| `gamecfg/<game>.txt` | the settings for one game (shared by its discs); these win over `settings.txt` |
| `config.txt` | optional settings file ([SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md)) |
| `last.txt` | the last game played; the launcher starts on it |

## Settings

X in the launcher opens the settings for all games; the HOME menu in a game opens them for that game or for all
games. Every page, the core options and the `config.txt` keys: [SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md).

## Features

- **Launcher** that remembers the last game; multi-disc games (files named "... (Disc N) ...") are one entry
- **HOME menu** in game: resume, save and load states (4 slots), change disc (the lid opens as on a PlayStation),
  settings for this game or all games, reset, quit
- **Settings pages:** display, controls, system, and every core option by category; most changes apply at once
- **Display:** 4:3 picture on the TV and the GamePad, six filters switchable in game (bilinear, nearest,
  de-dither, xBR, xBR strong edges only, reverse anti-aliasing), PlayStation dithering on or off
- **Up to four players**: GamePad, Pro Controller and Classic Controller; players 3 and 4 through the multitap
- **Rumble** on the GamePad and Pro Controller (DualShock controller type)
- **Light guns** with the Wii Remote's pointer (needs the sensor bar) or the GamePad's touch screen; gun games are
  recognised by their disc serial (Point Blank, Area 51 so far)

## Controls

| Action | Launcher | In game |
|---|---|---|
| Move | D-pad or left stick (L/R: a page) | D-pad, sticks = PlayStation D-pad, sticks |
| Start a game | A | — |
| Settings | X (B goes back) | — |
| Cross Circle Square Triangle | — | B A Y X (positions as on a PlayStation pad) |
| L1 R1 / L2 R2 | — | L R / ZL ZR |
| Start / Select | — | + / − |
| L3 / R3 | — | stick clicks |
| HOME menu | — | HOME (B or HOME again resumes) |
| Save / load state | — | hold − and press L / R |
| Next / previous filter | — | hold − and press ZR / ZL |
| Dithering on/off | — | hold − and press Y |
| Quit | HOME | hold − and + for a second, or HOME then Quit to the Wii U Menu |

Player 1 is the GamePad and the first Pro or Classic Controller; the next controllers are players 2–4 ("Player 1
is" on the Controls page changes this). Analog games such as Ape Escape need the DualShock controller type
(Controls page). A Wii Remote without a Pro or Classic Controller is never a pad: it works the menus and is a light
gun in gun games.

**Light gun** (gun games turn it on by themselves; the Controls page's "Light gun" for others): the Wii Remote's
pointer aims, B shoots, A and 1 are the gun's buttons, + is Start, and a shot off the picture reloads. A tap on
the GamePad's picture shoots there; a tap beside it or D-pad left reloads. Two players: two Wii Remotes, or a Wii
Remote and the GamePad's touch screen.

## Building for Wii U

See [BUILDING-WiiU.md](wiiu/BUILDING-WiiU.md).

## Credits

- **PCSX ReARMed** — notaz (Gražvydas Ignotas) and the PCSX ReARMed contributors.
- **PCSX, PCSX-df, PCSX-Revolution and PCSX Reloaded**, which PCSX ReARMed is built on, and their authors.
- **Lightrec** — Paul Cercueil, the MIPS-to-PowerPC recompiler this build uses, with **GNU Lightning** below it.
- **unai GPU** (PCSX4ALL) — Unai, senquack and contributors; and the **P.E.Op.S.** GPU and SPU authors.
- **libretro** — the libretro API and libretro-common, which the app uses to talk to the core.
- **Beetle PSX** (Mednafen) — used as a reference to check emulation fixes; this build's code is our own.
- **xBR** shaders — Hyllian; **reverse anti-aliasing** — Christoph Feck, shader version by Hyllian.
- **wut** (Wii U toolchain & library) — the devkitPro / wut team.
- **CafeGLSL** — Exzap; the shader compiler used to build the GX2 shaders.
- **Roboto font** — The Roboto Project Authors (SIL Open Font License).
- **Wii U build & optimizations** — perfcrash26, with Claude (see below).

## Known issues

See [KNOWN-ISSUES-WiiU.md](wiiu/KNOWN-ISSUES-WiiU.md), by build, the latest first.

## More

- [BUILD-NOTES-WiiU.md](wiiu/BUILD-NOTES-WiiU.md): what's new, by build
- [BENCHES-WiiU.md](wiiu/BENCHES-WiiU.md): speed per game, by build
- [KNOWN-ISSUES-WiiU.md](wiiu/KNOWN-ISSUES-WiiU.md): known issues, by build
- [SETTINGS-WiiU.md](wiiu/SETTINGS-WiiU.md): every setting
- [DESIGN-WiiU.md](wiiu/DESIGN-WiiU.md): what makes the Wii U build fast, and what's next
- [BUILDING-WiiU.md](wiiu/BUILDING-WiiU.md): building from source

## AI / Claude Disclosure

This Wii U build — the threading and multi-core layout, the recompiler fixes, the GX2 display and filters, the AX
audio, the emulation fixes, the launcher and menus, and the build and test tooling — was developed by perfcrash26
working with **Claude (Anthropic's AI coding assistant, via Claude Code)**. Claude wrote and edited the code, ran
the build-and-test cycles, and analyzed the profiling data; every change was directed and reviewed, and tested in
an emulator and on real hardware (the [build notes](wiiu/BUILD-NOTES-WiiU.md#experimental) list what is not
yet tested on a console). The PCSX ReARMed emulator is the work of its developers (see Credits).
