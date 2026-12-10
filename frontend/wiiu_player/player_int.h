/* pcsx_player internals shared by player.c (core glue, main loop) and player_menu.c (launcher, in-game menu,
 * settings). Not a public interface. */
#ifndef PLAYER_INT_H
#define PLAYER_INT_H
#include <stdint.h>
#include "libretro.h"

#define HOME_DIR "fs:/vol/external01/wiiu/pcsx"
#define MAX_GAMES 200

void plog(const char *fmt, ...);

/* core options as the core sees them (GET_VARIABLE), and their v2 descriptions (NULL if the core gave none) */
void set_opt(const char *key, const char *val);
const char *get_opt(const char *key);
extern int vars_updated;
extern const struct retro_core_option_v2_definition *core_opt_defs;
extern const struct retro_core_option_v2_category *core_opt_cats;

/* frontend settings the menus change */
extern int cfg_unai;		/* renderer for the next start: 1 unai, 0 peops */
extern unsigned cfg_pad[4];	/* RETRO_DEVICE_* of players 1-4 */
extern int cfg_padmap;		/* 0: GamePad and controller 1 are player 1; 1: GamePad alone is player 1 */
extern int cfg_rumble;
extern int game_loaded;

/* game list (scan) */
extern char games[MAX_GAMES][300], names[MAX_GAMES][256];
extern int n_games;

/* disc control from the core (SET_DISK_CONTROL_EXT_INTERFACE), valid if dc_ok */
extern struct retro_disk_control_ext_callback dc;
extern int dc_ok;

/* save states: slot 1-4 for the loaded game */
int state_save_slot(int slot);
int state_load_slot(int slot);
int state_slot_used(int slot);

/* input: reads every controller (and in diag builds a test script) once; returns UI_B_* buttons held. One call per 1/60 s tick,
 * in game and in the menus. */
uint32_t player_poll_ui(void);

/* player_menu.c */
int menu_launcher(void);	/* the game to play (games[] index), -1: quit */
#ifdef WIIU_DIAG
int menu_autostart(int n, const char *name);	/* test keys: launcher entry n (1-based) or the first name match, else -1 */
#endif
int menu_ingame(void);			/* 1: quit to the Wii U Menu, 0: resume */
void settings_load_global(void);	/* settings.txt: before the core reads its options */
void settings_load_game(int g);		/* gamecfg/<game>.txt: after the game is chosen */
void settings_apply(void);		/* both layers over the defaults and config.txt */
void discs_setup(int g);		/* after the game loads: the other discs of a "(Disc N)" set */
void discs_tick(void);			/* each frame: closes the lid after a disc change */
int game_disc_count(int g);
#endif
