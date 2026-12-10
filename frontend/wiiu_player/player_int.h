/* pcsx_player internals shared by player.c (core glue, main loop), player_config.c (options, config.txt),
 * player_input.c (controllers, rumble) and player_menu.c (launcher, in-game menu, settings). Not a public interface. */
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

/* player_config.c: core options and config.txt (see its header for the keys) */
extern int n_opts;
void filter_step(int d);		/* - ZR / - ZL in game: next / previous display filter */
void dither_toggle(void);		/* - Y in game: PS1 dithering on / off */
void take_defaults(const struct retro_variable *v);
void take_defaults_v2(const struct retro_core_options_v2 *o);
void read_config(void);
void apply_our_options(void);		/* ours, config.txt's opt.<key>, then the settings files */
extern int cfg_split, cfg_defer, cfg_snap, cfg_flip;
#ifdef WIIU_DIAG
extern int cfg_autostart, cfg_exit_frames, cfg_test_save, cfg_test_load;
extern int cfg_test_hold, cfg_test_filter_ms, cfg_test_toggle, cfg_test_rumble, cfg_xferbatch;
extern char cfg_test_input[300], cfg_autostart_name[100];
#endif

/* player_input.c: controllers (players 1-4, light guns) and rumble */
#define PLAYERS 4
extern int quit_hold;			/* ticks - and + have been held together */
extern uint32_t vpad_hold_raw;		/* every controller's buttons as GamePad bits: combos and menus */
void read_pads(void);
void input_poll(void);
int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id);
bool set_rumble_state(unsigned port, enum retro_rumble_effect effect, uint16_t strength);
void rumble_update(int stop);		/* each frame; stop=1 when the game pauses or ends */
#ifdef WIIU_DIAG
void load_test_input(const char *path);
#endif

/* player_settings.c: the settings files (settings.txt, gamecfg/<game>.txt) as key/value layers */
#define KV_MAX 160
typedef struct {
	int n, dirty;
	char key[KV_MAX][72], val[KV_MAX][64];
} kvs;
extern kvs st_global, st_game;		/* all games, this game */
extern char game_cfg_path[400], game_title[256];
extern const char *const pad_names[3], *const pad_labels[3];	/* controller types: settings values and page labels */
void kv_save(kvs *s, const char *path);
void live_value(const char *k, char *out, size_t n);	/* the value a key has right now */
void setting_change(kvs *scope, const char *k, const char *v);
void scope_reset(kvs *scope);
void display_name(int g, char *out, size_t n);	/* player_menu.c: the game's name without extension and disc part */

/* player_menu.c */
int menu_launcher(void);	/* the game to play (games[] index), -1: quit */
#ifdef WIIU_DIAG
int menu_autostart(int n, const char *name);	/* test keys: launcher entry n (1-based) or the first name match, else -1 */
#endif
int menu_ingame(void);			/* 1: quit to the Wii U Menu, 0: resume */
void settings_load_global(void);	/* player_settings.c: settings.txt, before the core reads its options */
void settings_load_game(int g);		/* gamecfg/<game>.txt: after the game is chosen */
void settings_apply(void);		/* both layers over the defaults and config.txt */
void discs_setup(int g);		/* after the game loads: the other discs of a "(Disc N)" set */
void discs_tick(void);			/* each frame: closes the lid after a disc change */
int game_disc_count(int g);
#endif
