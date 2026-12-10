# Bench input scripts

Per-game input for `pcsx_bench` runs with `input=script:<name>` (list.txt key). The bench reads `<name>.txt`
from the job files: bundled in the wuhb (`fs:/vol/content`), else the app's bench dir on the card. Format is in
`bench.c` above `input_state()`.

Each script takes the game from boot to gameplay, checked with screenshots (`shots=1`) on the x86 build and in
Cemu, then by matching hashes on the console:

| Script   | Game (US disc)                 | Path                                          | Gameplay from frame |
|----------|--------------------------------|-----------------------------------------------|---------------------|
| ctr.txt  | CTR - Crash Team Racing        | Time Trial, race                              | ~4800               |
| drv2.txt | Driver 2 (Disc 1)              | Take a Ride                                   | ~6000               |
| mvc.txt  | Marvel vs. Capcom              | Training mode fight                           | ~7000               |
| mgs.txt  | Metal Gear Solid (Disc 1)      | New Game, Normal, the dock                    | ~13500              |
| q2.txt   | Quake II                       | Single Player, Medium, first level            | ~15000              |
| crash.txt | Crash Bandicoot                | Start Game, N. Sanity Beach (runs, jumps)     | ~3000               |
| spyro.txt | Spyro the Dragon               | Start Game, intro skipped, Artisans (runs)    | ~4800               |
| tekken.txt | Tekken 3                      | Arcade, first fight (walks in, attacks)       | ~2400 (lost ~5000)  |
| gt2arc.txt | Gran Turismo 2 (Arcade Mode)  | Single Player race, accelerating              | ~5000 (barrier ~6600) |
| ff7.txt  | Final Fantasy VII (Disc 1)     | New Game, opening film, Midgar station        | ~10800              |
| thps2.txt | Tony Hawk's Pro Skater 2 (.ccd) | Career, the Hangar (skates, ollies)         | ~4200               |
| sotn.txt | Castlevania: Symphony of the Night | Richter prologue (climbs, whips) to Dracula | ~2200             |
| ehrgeiz.txt | Ehrgeiz                     | Arcade, Godhand, first fight                  | ~2500               |
| ff8.txt  | Final Fantasy VIII (Disc 1)    | New Game, opening film, infirmary, corridor, classroom | ~21400 (classroom ~29500) |
| gdarius.txt | G. Darius                   | Stage 1 (shoots, weaves)                      | ~2400               |
| dredd.txt | Judge Dredd                   | Hit the Streets, level 1-1 (pad, walks and shoots) | ~3300          |
| r4.txt   | R4 - Ridge Racer Type 4        | Grand Prix, first race (accelerates)          | ~6600               |
| rr.txt   | Ridge Racer                    | First race (accelerates)                      | ~1500               |
| sh.txt   | Silent Hill                    | Normal, Harry in the foggy street (walks)     | ~2400               |
| tobal2.txt | Tobal 2 (Japan)              | First fight (attacks, moves)                  | ~1200               |

Most of the 2026-11-20 scripts are generated: an exact copy of `input=mash` up to the gameplay frame, then a
gameplay pattern without START (it pauses most games). `mash <from> <to>` (FF8) runs the mash pattern only until
`<to>`. Script lines are at most 159 characters (a longer comment line breaks the script).

No script needed: Final Fantasy IX (Disc 1) reaches Zidane's room with `input=mash2` (~13500); Gran Turismo 2
(Simulation Mode) runs its attract race replay with `input=none` (~3000).

Frame numbers depend on the emulation settings (these were made with `defer=5`, unai, HLE BIOS); a script made for one
setup may miss menus in another, so check new setups with shots before a console run.
