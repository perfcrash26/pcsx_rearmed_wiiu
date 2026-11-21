# PCSX ReARMed Upscaled: benches

Speed measured on a Wii U with an automated benchmark build (not part of this repository), with the default
settings (`split` off). Each game runs a scripted path into gameplay with frame pacing off, so it runs as fast as
it can; 100% = PlayStation speed. In normal play the speed is held at 100%.

- Known problems per game: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md)

## r26-Exp1

| Game | Speed (uncapped) | Notes |
|---|---|---|
| Final Fantasy IX | 516% | |
| Final Fantasy VII | 481% | |
| Omega Boost | 430% | short stutters in the launch scenes |
| Crash Bandicoot | 420% | |
| Quake II | 407% | |
| Metal Gear Solid | 388% | |
| Marvel vs. Capcom | 354% | |
| Spyro the Dragon | 341% | |
| Driver 2 | 333% | |
| Tony Hawk's Pro Skater 2 | 308% | pauses on some disc reads (`.ccd` image) |
| Crash Team Racing | 303% | |
| Gran Turismo 2 (Arcade) | 271% | |
| Gran Turismo 2 (Simulation) | 247% | |
| Tekken 3 | 146% | the slowest game tested; full speed with little to spare |

Each run is 1.5 to 5 minutes of emulated time, including the game's loading; measured with the unai renderer.
