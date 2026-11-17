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

No script needed: Final Fantasy IX (Disc 1) reaches Zidane's room with `input=mash2` (~13500); Gran Turismo 2
(Simulation Mode) runs its attract race replay with `input=none` (~3000).

Frame numbers depend on the emulation settings (these were made with `defer=5`, unai, HLE BIOS); a script made for one
setup may miss menus in another, so check new setups with shots before a console run.
