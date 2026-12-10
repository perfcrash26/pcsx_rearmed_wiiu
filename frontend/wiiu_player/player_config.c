/*
 * pcsx_player: core options and config.txt.
 * The core's option defaults arrive with SET_VARIABLES / SET_CORE_OPTIONS_V2 (take_defaults*), then ours
 * (apply_our_options), then config.txt's opt.<key> overrides, then the settings pages' files (player_menu.c).
 *
 * config.txt (key=value):
 *   opt.<core option>=<value>; gpu=unai|peops; analog=1 (player 1 DualShock); pad1..pad4=standard|dualshock|analog;
 *   padmap=shared|separate (controller 1 is player 1 with the GamePad, or player 2); rumble=on|off (or 1|0);
 *   filter=bilinear|nearest|dedither|xbr|xbr_hi|raa
 *   flip=0|3 (default 3: delayed flip), defer=<n> (deferred JIT compiles per frame, default 5), split=0|1 (default 1:
 *   unai on two GPU threads), snap=0|1 (default 1: flips taken on the GPU thread, so the display gets the finished
 *   frame; snap=0 takes them on the emu thread and can hand over the previous frame), gpucopy=0 (CPU copy at flip),
 *   fsraw=0|1 (default 1: disc reads below Aroma's FS hooks), preload=1 (whole disc image in RAM at load)
 *   gun=auto|off|guncon|justifier (light guns on ports 1-2; auto: gun games by disc serial, gun_db.c), gun_swap=on
 *   (swap guns 1 and 2), gun_cross=off (no crosshair for Wii Remote aim), gun_bar=auto|both|tv|gamepad (the
 *   sensor bars on during gun games, the TV bar and the GamePad's IR lights; auto: both, TV only while the GamePad
 *   is a touch gun next to a Remote); see gun.c. A Wii Remote without a Pro or Classic Controller is never a pad:
 *   a light gun in gun games, and it works the menus (D-pad, A, B, HOME).
 *
 * Diag builds (WIIU_DIAG=1, "Exp# diag"; everything below is compiled out of the plain "Exp#" build): the log also
 * goes out over UDP, a wuhb can bundle fs:/vol/content/player-defaults.txt (read before config.txt), games are also
 * scanned in sd:/wiiu/pcsx_bench/games, and config.txt takes test keys:
 *   autostart=<n> (launcher index, 1-based), autostart_name=<text> (first game whose name contains it),
 *   test_input=<file> (scripted buttons and "shot" points, one tick per frame / menu step; see script_feed),
 *   exit_frames=<n> (then quit; logs CEMU_RUN_DONE), test_save=<frame> / test_load=<frame> (save / load a state),
 *   test_hold=<n> (stop at frame n, show it with each filter for test_filter_ms, default 4000, logging
 *   "FILTER <k> <name>"; then quit), test_toggle=<n> (at frame n, step the filter and toggle dithering as the
 *   combos do, logs "FILTER 0 toggle"), test_rumble=<n> (player 1 strong motor on at frame n, off a second later),
 *   xferbatch=1 (experimental: CPU-to-VRAM transfers sent in pieces are queued as one upload, gpu.c)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"
#include "present_gx2.h"
#include "player_int.h"
#include "gun.h"

/* ---- core options: the core's defaults (SET_VARIABLES), then ours, then config.txt ---- */
#define MAX_OPTS 160
static char opt_key[MAX_OPTS][64], opt_val[MAX_OPTS][64];
int n_opts;

void set_opt(const char *key, const char *val)
{
	int i;
	for (i = 0; i < n_opts; i++)
		if (!strcmp(opt_key[i], key)) {
			snprintf(opt_val[i], sizeof(opt_val[i]), "%s", val);
			return;
		}
	if (n_opts >= MAX_OPTS)
		return;
	snprintf(opt_key[n_opts], sizeof(opt_key[0]), "%s", key);
	snprintf(opt_val[n_opts], sizeof(opt_val[0]), "%s", val);
	n_opts++;
}

const char *get_opt(const char *key)
{
	int i;
	for (i = 0; i < n_opts; i++)
		if (!strcmp(opt_key[i], key))
			return opt_val[i];
	return NULL;
}

/* in-game display controls (- ZR / - ZL / - Y): the name goes up on screen for 2 s */
int vars_updated;	/* an option changed: the core rereads them (GET_VARIABLE_UPDATE) on its next frame */
void filter_step(int d)
{
	int f = (present_filter + d + PRESENT_FILTERS) % PRESENT_FILTERS;
	char t[32], *p;
	present_filter_set(f);
	snprintf(t, sizeof(t), "FILTER: %s", present_filter_name(f));
	for (p = t; *p; p++)
		if (*p >= 'a' && *p <= 'z')
			*p -= 'a' - 'A';
	present_osd(t);
	plog("filter: %s", present_filter_name(f));
}

void dither_toggle(void)
{
	const char *v = get_opt("pcsx_rearmed_dithering");
	int was_on = !v || strcmp(v, "disabled");
	set_opt("pcsx_rearmed_dithering", was_on ? "disabled" : "enabled");
	vars_updated = 1;
	present_osd(was_on ? "DITHER: OFF" : "DITHER: ON");
	plog("dithering: %s", was_on ? "off" : "on");
}

/* "Description; default|other|..." -> default */
void take_defaults(const struct retro_variable *v)
{
	for (; v && v->key; v++) {
		const char *semi = v->value ? strchr(v->value, ';') : NULL;
		char def[64];
		size_t n;
		if (!semi || get_opt(v->key))
			continue;
		semi++;
		while (*semi == ' ')
			semi++;
		n = strcspn(semi, "|");
		if (n >= sizeof(def))
			n = sizeof(def) - 1;
		memcpy(def, semi, n);
		def[n] = 0;
		set_opt(v->key, def);
	}
}

/* the v2 descriptions (SET_CORE_OPTIONS_V2): kept for the settings pages, defaults taken as above */
const struct retro_core_option_v2_definition *core_opt_defs;
const struct retro_core_option_v2_category *core_opt_cats;
void take_defaults_v2(const struct retro_core_options_v2 *o)
{
	const struct retro_core_option_v2_definition *d;
	if (!o)
		return;
	core_opt_defs = o->definitions;
	core_opt_cats = o->categories;
	for (d = o->definitions; d && d->key; d++)
		if (!get_opt(d->key))
			set_opt(d->key, d->default_value ? d->default_value : d->values[0].value ? d->values[0].value : "");
}

/* disc image reads: fsraw=1 (default) reads below Aroma's file system hooks (fsraw_wiiu.c: Aroma's IO thread can
 * hang a core mid-read); preload=1 reads the whole image into RAM at load instead (backup: ~27 s per 580 MB) */
#include "fsraw_wiiu.h"
extern int pcsxr_wiiu_cd_preload __attribute__((weak));
int cfg_split = 1;	/* split=1 (default): unai over two GPU threads (cores 2 and 0) */
int cfg_defer = 5, cfg_snap = 1, cfg_flip = 3;
int cfg_unai = 1;
#ifdef WIIU_DIAG	/* test keys (diag builds), see the header */
int cfg_autostart = 0, cfg_exit_frames = 0;
char cfg_test_input[300], cfg_autostart_name[100];	/* test_input=<file>: scripted buttons and screenshots, see script_feed */
int cfg_test_save = 0, cfg_test_load = 0;	/* test: save a state at frame N, load it at frame M */
int cfg_test_hold = 0, cfg_test_filter_ms = 4000, cfg_test_toggle = 0, cfg_test_rumble = 0;
int cfg_xferbatch;
#endif
static char cfg_overrides[MAX_OPTS][2][64];
static int n_overrides;

static void strip(char *s)
{
	size_t n = strlen(s);
	while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
		s[--n] = 0;
}

static void read_config_file(const char *path)
{
	char buf[256];
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	while (fgets(buf, sizeof(buf), f)) {
		char *eq, *s;
		if (!strchr(buf, '\n') && !feof(f)) {	/* longer than buf: skip the whole line */
			int c;
			while ((c = fgetc(f)) != EOF && c != '\n')
				;
			plog("config: skipped a line over %u characters in %s", (unsigned)sizeof(buf) - 2, path);
			continue;
		}
		strip(buf);
		for (s = buf; *s == ' '; s++)
			;
		memmove(buf, s, strlen(s) + 1);
		if (!buf[0] || buf[0] == '#' || !(eq = strchr(buf, '=')))
			continue;
		*eq++ = 0;
		strip(buf);	/* "key = value" */
		while (*eq == ' ')
			eq++;
		if (!strcmp(buf, "gpu"))
			cfg_unai = strcmp(eq, "peops") != 0;
		else if (!strcmp(buf, "flip"))
			cfg_flip = atoi(eq);
		else if (!strcmp(buf, "split"))
			cfg_split = atoi(eq);
		else if (!strcmp(buf, "gpucopy"))
			present_gpu_copy = atoi(eq);
		else if (!strcmp(buf, "defer"))
			cfg_defer = atoi(eq);
		else if (!strcmp(buf, "snap"))
			cfg_snap = atoi(eq);
		else if (!strcmp(buf, "fsraw"))
			wiiu_fsraw_on = atoi(eq);
		else if (!strcmp(buf, "preload") && &pcsxr_wiiu_cd_preload)
			pcsxr_wiiu_cd_preload = atoi(eq);
		else if (!strcmp(buf, "analog"))
			cfg_pad[0] = atoi(eq) ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1) : RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);
		else if (!strncmp(buf, "pad", 3) && buf[3] >= '1' && buf[3] <= '4' && !buf[4])
			cfg_pad[buf[3] - '1'] = !strcmp(eq, "dualshock") ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1) :
						 !strcmp(eq, "analog") ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0) :
						 RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);
		else if (!strcmp(buf, "padmap"))
			cfg_padmap = !strcmp(eq, "separate");
		else if (!strcmp(buf, "rumble"))
			cfg_rumble = atoi(eq) || !strcmp(eq, "on");
		else if (!strcmp(buf, "filter"))
			present_filter = present_filter_parse(eq);
#ifdef WIIU_DIAG
		else if (!strcmp(buf, "xferbatch"))
			cfg_xferbatch = atoi(eq);
		else if (!strcmp(buf, "autostart"))
			cfg_autostart = atoi(eq);
		else if (!strcmp(buf, "exit_frames"))
			cfg_exit_frames = atoi(eq);
		else if (!strcmp(buf, "test_save"))
			cfg_test_save = atoi(eq);
		else if (!strcmp(buf, "test_hold"))
			cfg_test_hold = atoi(eq);
		else if (!strcmp(buf, "test_filter_ms"))
			cfg_test_filter_ms = atoi(eq);
		else if (!strcmp(buf, "test_toggle"))
			cfg_test_toggle = atoi(eq);
		else if (!strcmp(buf, "test_rumble"))
			cfg_test_rumble = atoi(eq);
		else if (!strcmp(buf, "test_load"))
			cfg_test_load = atoi(eq);
		else if (!strcmp(buf, "autostart_name"))
			snprintf(cfg_autostart_name, sizeof(cfg_autostart_name), "%s", eq);
		else if (!strcmp(buf, "test_input"))
			snprintf(cfg_test_input, sizeof(cfg_test_input), "%s", eq);
#endif
		else if (gun_setting(buf, eq))
			;
		else if (!strncmp(buf, "opt.", 4) && n_overrides < MAX_OPTS) {
			snprintf(cfg_overrides[n_overrides][0], 64, "%s", buf + 4);
			snprintf(cfg_overrides[n_overrides][1], 64, "%s", eq);
			n_overrides++;
		}
	}
	fclose(f);
}

/* the card's config.txt; diag builds first read the defaults a diag wuhb can bundle */
void read_config(void)
{
#ifdef WIIU_DIAG
	read_config_file("fs:/vol/content/player-defaults.txt");
#endif
	read_config_file(HOME_DIR "/config.txt");
}

void apply_our_options(void)
{
	int i;
	set_opt("pcsx_rearmed_memcard1", "serial");	/* the core keeps <serial>_1.mcd in saves/ */
	set_opt("pcsx_rearmed_frameskip_type", "disabled");
	for (i = 0; i < n_overrides; i++)
		set_opt(cfg_overrides[i][0], cfg_overrides[i][1]);
	settings_apply();	/* the menu's settings files over config.txt */
}
