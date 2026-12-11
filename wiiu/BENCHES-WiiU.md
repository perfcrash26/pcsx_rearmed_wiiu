# PCSX ReARMed Upscaled: benches

Measured on a Wii U with the diag build's benchmark app: a scripted path into gameplay, frame pacing off, default
settings, unai renderer. 100% = PlayStation speed; in normal play the speed is held at 100%. Each run is 1.5 to 5
minutes of emulated time, loading included.

## r26-Exp2

23 games (2026-12-10), the Exp2 code built as the diag build (the plain build has no benchmark app), split
rendering on. Same method; the runs are 1 to 8 minutes of emulated time and differ from the Exp1 runs, so
compare games within a table, not across them.

| Game | Speed |
|---|---|
| Final Fantasy IX | 645% |
| Final Fantasy VII | 622% |
| Judge Dredd | 613% |
| Omega Boost | 594% |
| Metal Gear Solid | 558% |
| Final Fantasy VIII | 558% |
| Quake II | 527% |
| Crash Bandicoot | 521% |
| Castlevania: Symphony of the Night | 515% |
| G-Darius | 490% |
| Spyro the Dragon | 469% |
| Marvel vs. Capcom | 468% |
| Tony Hawk's Pro Skater 2 | 459% |
| Crash Team Racing | 420% |
| Driver 2 | 416% |
| Silent Hill | 414% |
| Ridge Racer | 411% |
| Gran Turismo 2 (Arcade) | 387% |
| R4: Ridge Racer Type 4 | 367% |
| Gran Turismo 2 (Simulation) | 299% |
| Ehrgeiz | 252% |
| Tekken 3 | 226% |
| Tobal 2 | 219% |

## r26-Exp1

Split rendering off (the Exp1 default).

| Game | Speed | Notes |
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
| Tekken 3 | 146% | slowest tested |
