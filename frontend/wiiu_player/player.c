/*
 * pcsx_player: a playable Wii U frontend for the pcsx_rearmed libretro core:
 *   - GPU thread on core 2 (gpu_thread_rendering, the core's default "auto"), CD read-ahead 12 (the default)
 *   - GX2 present on its own thread, core 0 (present_gx2.c): each flip is copied by the GPU, shown through the
 *     selected display filter
 *   - AX audio output, emulation paced by the audio clock (audio_ax.c)
 *   - unai renderer (BUILTIN_GPU=dual lets config.txt pick peops instead)
 * The core gets every option's default the way RetroArch passes them (SET_CORE_OPTIONS_V2: the labels, help and
 * categories also feed the settings pages). Launcher, HOME menu and settings: player_menu.c on the GX2 overlay (ui/).
 *
 * Files: sd:/wiiu/pcsx/ games/ (cue/chd/pbp/iso/exe/m3u/ccd, one level of subfolders), saves/ (memory cards per
 * game serial, save states), system/ (BIOS: scph*.bin, optional; HLE otherwise), settings.txt and gamecfg/<game>.txt
 * (written by the settings pages), config.txt, last.txt.
 * Controls: positions as on a PS1 pad (B Cross, A Circle, Y Square, X Triangle), L/R L1/R1, ZL/ZR L2/R2,
 * + Start, - Select, sticks and stick clicks. GamePad, Pro and Classic Controllers (players 1-4, see the input
 * section). HOME: the menu (resume, save / load state slots 1-4, disc, settings for this game / all games, reset,
 * quit). Hold - and + for 1 s: quit (memory cards are flushed).
 * Hold - and press L: save a state (slot 1, saves/<game>.state); hold - and press R: load it.
 * Hold - and press ZR / ZL: next / previous display filter; hold - and press Y: PS1 dithering on/off (shown for 2 s).
 *
 * config.txt (key=value):
 *   opt.<core option>=<value>; gpu=unai|peops; analog=1 (player 1 DualShock); pad1..pad4=standard|dualshock|analog;
 *   padmap=shared|separate (controller 1 is player 1 with the GamePad, or player 2); rumble=0|1; filter=bilinear|nearest|dedither|xbr|xbr_hi|raa
 *   flip=0|3 (default 3: delayed flip), defer=<n> (deferred JIT compiles per frame, default 5), split=1 (unai on two
 *   GPU threads), snap=0|1 (default 1, 0 with zc=1: flips taken on the GPU thread, so the display gets the finished
 *   frame; snap=0 takes them on the emu thread and can hand over the previous frame), gpucopy=0 (CPU copy at
 *   flip), zc=1 (zero-copy present),
 *   zcs=0|1 (with zc=1: copy single-buffered flips, default 1), fsraw=0|1 (default 1: disc reads below Aroma's FS
 *   hooks), preload=1 (whole disc image in RAM at load)
 *   gun=auto|off|guncon|justifier (light guns on ports 1-2; auto: gun games by disc serial, gun_db.c), gun_swap=on
 *   (swap guns 1 and 2), gun_cross=off (no crosshair for Wii Remote aim), gun_bar=auto|both|tv|gamepad (the
 *   sensor bars on during gun games, the TV bar and the GamePad's IR lights; auto: both, TV only while the GamePad
 *   is a touch gun next to a Remote); see gun.c. A Wii Remote
 *   without a Pro or Classic Controller is never a pad: a light gun in gun games, and it works the menus (D-pad,
 *   A, B, HOME).
 *
 * Diag builds (WIIU_DIAG=1, "Exp# diag"; everything below is compiled out of the plain "Exp#" build): the log also
 * goes out over UDP, a wuhb can bundle fs:/vol/content/player-defaults.txt (read before config.txt), games are also
 * scanned in sd:/wiiu/pcsx_bench/games, and config.txt takes test keys:
 *   autostart=<n> (launcher index, 1-based), autostart_name=<text> (first game whose name contains it),
 *   test_input=<file> (scripted buttons and "shot" points, one tick per frame / menu step; see script_feed),
 *   exit_frames=<n> (then quit; logs CEMU_RUN_DONE), test_save=<frame> / test_load=<frame> (save / load a state),
 *   test_hold=<n> (stop at frame n, show it with each filter for test_filter_ms, default 4000, logging
 *   "FILTER <k> <name>"; then quit), test_toggle=<n> (at frame n, step the filter and toggle dithering as the
 *   combos do, logs "FILTER 0 toggle"), test_rumble=<n> (player 1 strong motor on at frame n, off a second later)
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

#include "libretro.h"

#include <coreinit/cache.h>
#include <coreinit/systeminfo.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#include <sysapp/launch.h>
#include <vpad/input.h>
#include <whb/log.h>
#include <whb/log_cafe.h>
#ifdef WIIU_DIAG
#include <whb/log_udp.h>
#endif
#include <whb/proc.h>
#include "present_gx2.h"
#include "audio_ax.h"
#include "player_int.h"
#include "gun.h"
#include "ui/ui.h"

extern char CdromId[10];	/* the core's disc serial (libpcsxcore/misc.c), set by retro_load_game */

#ifndef PLAYER_VERSION
#define PLAYER_VERSION "dev"
#endif
#ifdef WIIU_DIAG
#define TEST_GAMES "fs:/vol/external01/wiiu/pcsx_bench/games"
#endif

/* ---- log: the Cafe log (OSReport); diag builds also send it over UDP, tagged like the bench ---- */
static OSTime t_start;
void plog(const char *fmt, ...)
{
	char buf[600];
	va_list ap;
	uint32_t ms = (uint32_t)OSTicksToMilliseconds(OSGetSystemTime() - t_start);
	int n = snprintf(buf, sizeof(buf), "[pcsx-player +%u.%03u] ", ms / 1000, ms % 1000);
	va_start(ap, fmt);
	vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
	va_end(ap);
	WHBLogPrint(buf);
}

/* the logger symbol fsraw_wiiu.c (and in diag builds pcsx_prof.c) calls */
void blog(const char *fmt, ...)
{
	char buf[600];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	plog("%s", buf);
}

static void core_log(enum retro_log_level level, const char *fmt, ...)
{
	char buf[600];
	va_list ap;
	if (level < RETRO_LOG_INFO)
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	buf[strcspn(buf, "\r\n")] = 0;
	plog("core: %s", buf);
}

/* the core calls this after writing code (Lightrec) on builds without its own */
void wiiu_clear_cache(void *start, void *end)
{
	DCFlushRange(start, (uintptr_t)end - (uintptr_t)start);
	ICInvalidateRange(start, (uintptr_t)end - (uintptr_t)start);
}

/* ---- core options: the core's defaults (SET_VARIABLES), then ours, then config.txt ---- */
#define MAX_OPTS 160
static char opt_key[MAX_OPTS][64], opt_val[MAX_OPTS][64];
static int n_opts;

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
static void filter_step(int d)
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

static void dither_toggle(void)
{
	const char *v = get_opt("pcsx_rearmed_dithering");
	int was_on = !v || strcmp(v, "disabled");
	set_opt("pcsx_rearmed_dithering", was_on ? "disabled" : "enabled");
	vars_updated = 1;
	present_osd(was_on ? "DITHER: OFF" : "DITHER: ON");
	plog("dithering: %s", was_on ? "off" : "on");
}

/* "Description; default|other|..." -> default */
static void take_defaults(const struct retro_variable *v)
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
static void take_defaults_v2(const struct retro_core_options_v2 *o)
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

/* ---- config ---- */
/* defer=N: after N JIT compiles in a frame, new blocks are interpreted and compiled in the audio pacing wait */
extern int lightrec_defer_max __attribute__((weak));
extern unsigned int lightrec_frame_compiles __attribute__((weak));
extern int lightrec_plugin_idle_compile(int max) __attribute__((weak));
static int player_idle_compile(void)
{
	return lightrec_plugin_idle_compile(1);
}
extern int gpulib_split(int on) __attribute__((weak));
/* disc image reads: fsraw=1 (default) reads below Aroma's file system hooks (fsraw_wiiu.c: Aroma's IO thread can
 * hang a core mid-read); preload=1 reads the whole image into RAM at load instead (backup: ~27 s per 580 MB) */
#if WIIU_FSRAW
#include "fsraw_wiiu.h"
#else
static const int wiiu_fsraw_on = 0;	/* WIIU_FSRAW=0 build: plain wut reads */
#endif
extern int pcsxr_wiiu_cd_preload __attribute__((weak));
static int cfg_split;	/* split=1: unai over two GPU threads (cores 2 and 0) */
/* zc=1: zero-copy (GX2 samples live VRAM). Default 0, copy at flip: a game can draw into the displayed area after
 * the flip, which zero-copy shows as stray lines over the picture */
static int cfg_zc;
static int cfg_defer = 5, cfg_snap = -1, cfg_flip = 3;
int cfg_unai = 1;
int game_loaded;
#ifdef WIIU_DIAG	/* test keys (diag builds), see the header */
static int cfg_autostart = 0, cfg_exit_frames = 0;
static char cfg_test_input[300], cfg_autostart_name[100];	/* test_input=<file>: scripted buttons and screenshots, see script_feed */
static int cfg_test_save = 0, cfg_test_load = 0;	/* test: save a state at frame N, load it at frame M */
static int cfg_test_hold = 0, cfg_test_filter_ms = 4000, cfg_test_toggle = 0, cfg_test_rumble = 0;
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
		else if (!strcmp(buf, "fsraw")) {
#if WIIU_FSRAW
			wiiu_fsraw_on = atoi(eq);
#else
			plog("fsraw: not in this build (WIIU_FSRAW=0)");
#endif
		}
		else if (!strcmp(buf, "preload") && &pcsxr_wiiu_cd_preload)
			pcsxr_wiiu_cd_preload = atoi(eq);
		else if (!strcmp(buf, "zc"))
			cfg_zc = atoi(eq);
		else if (!strcmp(buf, "zcs"))
			present_zc_single = atoi(eq);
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
static void read_config(void)
{
#ifdef WIIU_DIAG
	read_config_file("fs:/vol/content/player-defaults.txt");
#endif
	read_config_file(HOME_DIR "/config.txt");
}

static void apply_our_options(void)
{
	int i;
	set_opt("pcsx_rearmed_memcard1", "serial");	/* the core keeps <serial>_1.mcd in saves/ */
	set_opt("pcsx_rearmed_frameskip_type", "disabled");
	for (i = 0; i < n_overrides; i++)
		set_opt(cfg_overrides[i][0], cfg_overrides[i][1]);
	settings_apply();	/* the menu's settings files over config.txt */
}

/* ---- libretro callbacks ---- */
struct retro_disk_control_ext_callback dc;
int dc_ok;
static bool set_rumble_state(unsigned port, enum retro_rumble_effect effect, uint16_t strength);
static char sys_dir[300] = HOME_DIR "/system", save_dir[300] = HOME_DIR "/saves";
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static int frame_raw;

static bool environment(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = sys_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = save_dir;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
		enum retro_pixel_format f = *(const enum retro_pixel_format *)data;
		if (f == RETRO_PIXEL_FORMAT_RGB565 || f == RETRO_PIXEL_FORMAT_0RGB1555) {
			pixfmt = f;
			return true;
		}
		return false;
	}
	case RETRO_ENVIRONMENT_SET_VARIABLES:
		take_defaults((const struct retro_variable *)data);
		apply_our_options();
		return true;
	/* v2 options: the same defaults, plus labels, help and categories for the settings pages */
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned *)data = 2;
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		take_defaults_v2((const struct retro_core_options_v2 *)data);
		apply_our_options();
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
		take_defaults_v2(((const struct retro_core_options_v2_intl *)data)->us);
		apply_our_options();
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
		return true;
	/* disc swapping (player_menu.c) */
	case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
		*(unsigned *)data = 1;
		return true;
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
		dc = *(const struct retro_disk_control_ext_callback *)data;
		dc_ok = 1;
		return true;
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE: {
		const struct retro_disk_control_callback *o = data;
		memset(&dc, 0, sizeof(dc));
		dc.set_eject_state = o->set_eject_state;
		dc.get_eject_state = o->get_eject_state;
		dc.get_image_index = o->get_image_index;
		dc.set_image_index = o->set_image_index;
		dc.get_num_images = o->get_num_images;
		dc.replace_image_index = o->replace_image_index;
		dc.add_image_index = o->add_image_index;
		dc_ok = 1;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
		return true;
	case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
		((struct retro_rumble_interface *)data)->set_rumble_state = set_rumble_state;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *v = data;
		v->value = get_opt(v->key);
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = vars_updated;
		vars_updated = 0;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = core_log;
		return true;
	default:
		return false;
	}
}

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
	if (frame_raw || !data)
		return;	/* zero-copy took it, or a dupe */
	if (pixfmt == RETRO_PIXEL_FORMAT_RGB565)
		present_submit_rgb565(data, w, h, pitch);
}

extern int (*pl_vout_raw_cb)(const void *vram, int vram_ofs, int w, int h, int sstride);
/* snap=1: flips go into the GPU thread's command stream (gpu.c gpulib_queue_snap) and are taken there */
extern int gpulib_snap_mode __attribute__((weak)), gpulib_snap_flip __attribute__((weak));
extern int gpulib_queue_snap(int ofs, int w, int h, int sstride, int flags) __attribute__((weak));
extern void gpulib_sync(void) __attribute__((weak));
extern void (*gpu_async_snap_cb)(const void *vram, int ofs, int w, int h, int sstride, int flags) __attribute__((weak));
extern int gpulib_flip_same_buffer(void) __attribute__((weak));
extern int gpulib_draw_to_display(void) __attribute__((weak));

static int take_flip(const void *vram, int vram_ofs, int w, int h, int sstride, int same_buf, int draw2disp)
{
	const void *rows;
	int pitch;
	return (cfg_zc && present_submit_vram_f(vram, vram_ofs, w, h, sstride, same_buf, draw2disp)) ||
	       present_submit_raw_gpu(vram, vram_ofs, w, h, sstride) ||
	       present_submit_raw(vram, vram_ofs, w, h, sstride, &rows, &pitch);
}

static void snap_exec(const void *vram, int ofs, int w, int h, int sstride, int flags)
{
	take_flip(vram, ofs, w, h, sstride, flags & 1, (flags >> 1) & 1);
}

static int raw_vout(const void *vram, int vram_ofs, int w, int h, int sstride)
{
	int same_buf = gpulib_flip_same_buffer && gpulib_flip_same_buffer();
	int draw2disp = gpulib_draw_to_display && gpulib_draw_to_display();
	if (cfg_snap && &gpulib_snap_flip && gpulib_snap_flip) {
		if ((vram_ofs & 2047) + w * 2 <= 2048 && gpulib_queue_snap(vram_ofs, w, h, sstride, same_buf | draw2disp << 1)) {
			frame_raw = 1;
			return 1;
		}
		gpulib_sync();
	}
	if (take_flip(vram, vram_ofs, w, h, sstride, same_buf, draw2disp)) {
		frame_raw = 1;
		return 1;
	}
	return 0;
}

static int audio_ready;
static void audio_sample(int16_t l, int16_t r)
{
	int16_t s[2] = { l, r };
	if (audio_ready)
		audio_ax_push(s, 1);
}

static size_t audio_batch(const int16_t *d, size_t frames)
{
	if (audio_ready)
		audio_ax_push(d, frames);
	return frames;
}

/* ---- input: players 1-4 ----
 * The GamePad is player 1. Wii Remote channels 1-4 with a Pro Controller or a Classic Controller (Pro) are, with
 * padmap=shared (default), players 1-4 (the first one shares player 1 with the GamePad, so one Pro Controller alone
 * plays player 1), or with padmap=separate players 2-4 (GamePad alone is player 1). Players 3-4 need the core's
 * multitap (Controls page / opt.pcsx_rearmed_multitap=port 1): player N is the core's port N-1 either way. */
#define PLAYERS 4
static uint32_t pad_bits_p[PLAYERS];		/* RETRO_DEVICE_ID_JOYPAD_* bits */
static int16_t pad_axis_p[PLAYERS][2][2];	/* [player][stick][x,y] */
int cfg_padmap;				/* 0 shared, 1 separate */
int cfg_rumble = 1;
unsigned cfg_pad[PLAYERS] = {
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0),
	RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0), RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0),
};

struct map { uint32_t from; int to; };
static const struct map vpad_map[] = {
	{ VPAD_BUTTON_B, RETRO_DEVICE_ID_JOYPAD_B }, { VPAD_BUTTON_A, RETRO_DEVICE_ID_JOYPAD_A },
	{ VPAD_BUTTON_Y, RETRO_DEVICE_ID_JOYPAD_Y }, { VPAD_BUTTON_X, RETRO_DEVICE_ID_JOYPAD_X },
	{ VPAD_BUTTON_UP, RETRO_DEVICE_ID_JOYPAD_UP }, { VPAD_BUTTON_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN },
	{ VPAD_BUTTON_LEFT, RETRO_DEVICE_ID_JOYPAD_LEFT }, { VPAD_BUTTON_RIGHT, RETRO_DEVICE_ID_JOYPAD_RIGHT },
	{ VPAD_BUTTON_L, RETRO_DEVICE_ID_JOYPAD_L }, { VPAD_BUTTON_R, RETRO_DEVICE_ID_JOYPAD_R },
	{ VPAD_BUTTON_ZL, RETRO_DEVICE_ID_JOYPAD_L2 }, { VPAD_BUTTON_ZR, RETRO_DEVICE_ID_JOYPAD_R2 },
	{ VPAD_BUTTON_STICK_L, RETRO_DEVICE_ID_JOYPAD_L3 }, { VPAD_BUTTON_STICK_R, RETRO_DEVICE_ID_JOYPAD_R3 },
	{ VPAD_BUTTON_PLUS, RETRO_DEVICE_ID_JOYPAD_START }, { VPAD_BUTTON_MINUS, RETRO_DEVICE_ID_JOYPAD_SELECT },
	{ 0, 0 } };
/* Pro Controller and Classic Controller buttons as GamePad bits (same layout), then vpad_map */
static const struct { uint32_t pro, vpad; } pro_vpad[] = {
	{ WPAD_PRO_BUTTON_A, VPAD_BUTTON_A }, { WPAD_PRO_BUTTON_B, VPAD_BUTTON_B }, { WPAD_PRO_BUTTON_X, VPAD_BUTTON_X },
	{ WPAD_PRO_BUTTON_Y, VPAD_BUTTON_Y }, { WPAD_PRO_BUTTON_UP, VPAD_BUTTON_UP }, { WPAD_PRO_BUTTON_DOWN, VPAD_BUTTON_DOWN },
	{ WPAD_PRO_BUTTON_LEFT, VPAD_BUTTON_LEFT }, { WPAD_PRO_BUTTON_RIGHT, VPAD_BUTTON_RIGHT },
	{ WPAD_PRO_BUTTON_L, VPAD_BUTTON_L }, { WPAD_PRO_BUTTON_R, VPAD_BUTTON_R }, { WPAD_PRO_TRIGGER_ZL, VPAD_BUTTON_ZL },
	{ WPAD_PRO_TRIGGER_ZR, VPAD_BUTTON_ZR }, { WPAD_PRO_BUTTON_PLUS, VPAD_BUTTON_PLUS },
	{ WPAD_PRO_BUTTON_MINUS, VPAD_BUTTON_MINUS }, { WPAD_PRO_BUTTON_HOME, VPAD_BUTTON_HOME },
	{ WPAD_PRO_BUTTON_STICK_L, VPAD_BUTTON_STICK_L }, { WPAD_PRO_BUTTON_STICK_R, VPAD_BUTTON_STICK_R },
};
static const struct { uint32_t cl, vpad; } classic_vpad[] = {
	{ WPAD_CLASSIC_BUTTON_A, VPAD_BUTTON_A }, { WPAD_CLASSIC_BUTTON_B, VPAD_BUTTON_B },
	{ WPAD_CLASSIC_BUTTON_X, VPAD_BUTTON_X }, { WPAD_CLASSIC_BUTTON_Y, VPAD_BUTTON_Y },
	{ WPAD_CLASSIC_BUTTON_UP, VPAD_BUTTON_UP }, { WPAD_CLASSIC_BUTTON_DOWN, VPAD_BUTTON_DOWN },
	{ WPAD_CLASSIC_BUTTON_LEFT, VPAD_BUTTON_LEFT }, { WPAD_CLASSIC_BUTTON_RIGHT, VPAD_BUTTON_RIGHT },
	{ WPAD_CLASSIC_BUTTON_L, VPAD_BUTTON_L }, { WPAD_CLASSIC_BUTTON_R, VPAD_BUTTON_R },
	{ WPAD_CLASSIC_BUTTON_ZL, VPAD_BUTTON_ZL }, { WPAD_CLASSIC_BUTTON_ZR, VPAD_BUTTON_ZR },
	{ WPAD_CLASSIC_BUTTON_PLUS, VPAD_BUTTON_PLUS }, { WPAD_CLASSIC_BUTTON_MINUS, VPAD_BUTTON_MINUS },
	{ WPAD_CLASSIC_BUTTON_HOME, VPAD_BUTTON_HOME },
};

static int16_t axis(float v)
{
	int x = (int)(v * 32767.0f);
	return x > 32767 ? 32767 : x < -32767 ? -32767 : (int16_t)x;
}

static int quit_hold;	/* frames - and + have been held together */
static uint32_t vpad_hold_raw;	/* every controller's buttons as GamePad bits: combos and menus */

#ifdef WIIU_DIAG
/* test_input=<file> (diag builds): a button script for Cemu tests, one tick per read_pads (in game and in the menus):
 *   <tick> <ticks held> <button>[+<button>...]   (a b x y up down left right l r zl zr plus minus home; GamePad,
 *                                                 or p2.<button> .. p4.<button> for players 2-4)
 *   <tick> shot <name>                           (logs "SHOT <name>": the test driver takes a screenshot)
 *   <tick> <ticks held> touch <x> <y>            (GamePad touch at x, y of the 854 x 480 screen: the touch gun)
 *   <tick> <ticks held> remote<N> <x> <y> [<button>[+<button>...]]   (a Wii Remote on channel N pointing at x, y,
 *                                                 buttons b a 1 2 plus minus up down left right home z c; it stays
 *                                                 connected for the rest of the run) */
#define SCRIPT_MAX 256
enum { SCR_BUTTONS, SCR_TOUCH, SCR_REMOTE };
static struct {
	uint32_t tick, len, bits, player;
	char shot[40];
	int kind, x, y;			/* touch / remote lines: kind, point; player = Remote channel, bits = WPAD buttons */
} script[SCRIPT_MAX];
static int n_script;
static uint32_t input_tick;
static const struct { const char *name; uint32_t bit; } script_buttons[] = {
	{ "a", VPAD_BUTTON_A }, { "b", VPAD_BUTTON_B }, { "x", VPAD_BUTTON_X }, { "y", VPAD_BUTTON_Y },
	{ "up", VPAD_BUTTON_UP }, { "down", VPAD_BUTTON_DOWN }, { "left", VPAD_BUTTON_LEFT }, { "right", VPAD_BUTTON_RIGHT },
	{ "l", VPAD_BUTTON_L }, { "r", VPAD_BUTTON_R }, { "zl", VPAD_BUTTON_ZL }, { "zr", VPAD_BUTTON_ZR },
	{ "plus", VPAD_BUTTON_PLUS }, { "minus", VPAD_BUTTON_MINUS }, { "home", VPAD_BUTTON_HOME },
};

static void load_test_input(const char *path)
{
	char line[160];
	FILE *f = fopen(path, "r");
	if (!f) {
		plog("test_input: can't open %s", path);
		return;
	}
	while (fgets(line, sizeof(line), f) && n_script < SCRIPT_MAX) {
		unsigned t, len;
		char what[120], *tok, *save;
		if (line[0] == '#' || sscanf(line, "%u %119s", &t, what) != 2)
			continue;
		memset(&script[n_script], 0, sizeof(script[0]));
		script[n_script].tick = t;
		if (!strcmp(what, "shot")) {
			if (sscanf(line, "%*u %*s %39s", script[n_script].shot) == 1)
				n_script++;
			continue;
		}
		if (sscanf(line, "%u %u %119s", &t, &len, what) != 3)
			continue;
		script[n_script].len = len;
		if (!strcmp(what, "touch") || (!strncmp(what, "remote", 6) && what[6] >= '1' && what[6] <= '4')) {
			static const struct { const char *name; uint32_t bit; } wb[] = {
				{ "b", WPAD_BUTTON_B }, { "a", WPAD_BUTTON_A }, { "1", WPAD_BUTTON_1 }, { "2", WPAD_BUTTON_2 },
				{ "plus", WPAD_BUTTON_PLUS }, { "minus", WPAD_BUTTON_MINUS }, { "up", WPAD_BUTTON_UP },
				{ "down", WPAD_BUTTON_DOWN }, { "left", WPAD_BUTTON_LEFT }, { "right", WPAD_BUTTON_RIGHT },
				{ "home", WPAD_BUTTON_HOME }, { "z", WPAD_BUTTON_Z }, { "c", WPAD_BUTTON_C },
			};
			char btn[80] = "";
			script[n_script].kind = what[0] == 't' ? SCR_TOUCH : SCR_REMOTE;
			script[n_script].player = what[0] == 't' ? 0 : what[6] - '1';
			if (sscanf(line, "%*u %*u %*s %d %d %79s", &script[n_script].x, &script[n_script].y, btn) < 2)
				continue;
			for (tok = strtok_r(btn, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
				unsigned i;
				for (i = 0; i < sizeof(wb) / sizeof(wb[0]); i++)
					if (!strcmp(tok, wb[i].name))
						script[n_script].bits |= wb[i].bit;
			}
			n_script++;
			continue;
		}
		for (tok = strtok_r(what, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
			unsigned i;
			if (tok[0] == 'p' && tok[1] >= '1' && tok[1] <= '4' && tok[2] == '.') {
				script[n_script].player = tok[1] - '1';
				tok += 3;
			}
			for (i = 0; i < sizeof(script_buttons) / sizeof(script_buttons[0]); i++)
				if (!strcmp(tok, script_buttons[i].name))
					script[n_script].bits |= script_buttons[i].bit;
		}
		n_script++;
	}
	fclose(f);
	plog("test_input: %d lines from %s", n_script, path);
}

/* the scripted GamePad-style bits for player p at tick t (p 0 is the GamePad); logs the shot points once */
static uint32_t script_bits(uint32_t t, unsigned p)
{
	uint32_t b = 0;
	int i;
	for (i = 0; i < n_script; i++) {
		if (script[i].kind != SCR_BUTTONS)
			continue;	/* script_guns */
		if (script[i].shot[0]) {
			if (p == 0 && script[i].tick == t) {
				plog("SHOT %s", script[i].shot);
				OSSleepTicks(OSMillisecondsToTicks(2500));	/* hold still while the driver grabs the screen */
			}
		} else if (script[i].player == p && t >= script[i].tick && t < script[i].tick + script[i].len)
			b |= script[i].bits;
	}
	return b;
}

/* the scripted touch and Remote lines active at tick t, fed to the guns */
static void script_guns(uint32_t t)
{
	int i;
	for (i = 0; i < n_script; i++)
		if (script[i].kind != SCR_BUTTONS && t >= script[i].tick && t < script[i].tick + script[i].len) {
			if (script[i].kind == SCR_TOUCH)
				gun_feed_script_touch(script[i].x, script[i].y);
			else
				gun_feed_script_remote(script[i].player, script[i].x, script[i].y, script[i].bits);
		}
}

static void script_feed(void);
#else
#define script_feed() do { } while (0)
#endif

/* GamePad-style bits and sticks into a player's state */
static void add_player(unsigned p, uint32_t bits, float lx, float ly, float rx, float ry)
{
	const struct map *m;
	if (p >= PLAYERS)
		return;
	for (m = vpad_map; m->from; m++)
		if (bits & m->from)
			pad_bits_p[p] |= 1u << m->to;
	if (!pad_axis_p[p][0][0] && !pad_axis_p[p][0][1]) {
		pad_axis_p[p][0][0] = axis(lx);
		pad_axis_p[p][0][1] = axis(-ly);
	}
	if (!pad_axis_p[p][1][0] && !pad_axis_p[p][1][1]) {
		pad_axis_p[p][1][0] = axis(rx);
		pad_axis_p[p][1][1] = axis(-ry);
	}
}

/* the player a Wii Remote channel plays */
static unsigned channel_player(unsigned ch)
{
	return cfg_padmap ? ch + 1 : ch;
}

static int chan_type[4] = { -1, -1, -1, -1 };	/* last seen extension, for the log */

#ifdef WIIU_DIAG
/* read_pads: this tick's scripted buttons on top of the real ones, and the scripted guns */
static void script_feed(void)
{
	unsigned p;
	if (n_script) {
		for (p = 0; p < PLAYERS; p++) {
			uint32_t s = script_bits(input_tick, p);
			if (p == 0)
				vpad_hold_raw |= s;
			add_player(p, s, 0, 0, 0, 0);
			if (p == 0)
				gun_feed_gamepad(s);
			else
				gun_feed_pad_start(!!(s & VPAD_BUTTON_PLUS));
		}
		script_guns(input_tick);
	}
	input_tick++;
}
#endif

static void read_pads(void)
{
	/* the last sample of each controller stands until a new one comes or it disconnects: a read can find no new
	 * sample (the menus poll faster than the controllers send), and taking that as "nothing held" would turn a
	 * held button into repeated presses (a held HOME would open and close the menu) */
	static VPADStatus vs;
	static int vs_ok;
	static KPADStatus last_ks[4];
	static int ks_ok[4];
	VPADStatus fresh;
	VPADReadError ve;
	unsigned ch;
	memset(pad_bits_p, 0, sizeof(pad_bits_p));
	memset(pad_axis_p, 0, sizeof(pad_axis_p));
	vpad_hold_raw = 0;
	gun_begin();
	if (VPADRead(VPAD_CHAN_0, &fresh, 1, &ve) == 1 && ve == VPAD_READ_SUCCESS) {
		vs = fresh;
		vs_ok = 1;
	} else if (ve != VPAD_READ_NO_SAMPLES)
		vs_ok = 0;	/* GamePad gone */
	if (vs_ok) {
		vpad_hold_raw = vs.hold;
		add_player(0, vs.hold, vs.leftStick.x, vs.leftStick.y, vs.rightStick.x, vs.rightStick.y);
		gun_feed_touch(&vs);
		gun_feed_gamepad(vs.hold);
	}
	for (ch = 0; ch < 4; ch++) {
		KPADStatus k1, ks;
		KPADError ke = KPAD_ERROR_OK;
		uint32_t bits = 0;
		unsigned i;
		int type = -1, ext = -1;
		if (KPADReadEx((WPADChan)ch, &k1, 1, &ke) == 1 && ke == KPAD_ERROR_OK) {
			last_ks[ch] = k1;
			ks_ok[ch] = 1;
		} else if (ke != KPAD_ERROR_NO_SAMPLES)
			ks_ok[ch] = 0;	/* disconnected */
		if (ks_ok[ch]) {
			ks = last_ks[ch];
			ext = ks.extensionType;
			if (ext == WPAD_EXT_CORE || ext == WPAD_EXT_NUNCHUK || ext == WPAD_EXT_MPLUS || ext == WPAD_EXT_MPLUS_NUNCHUK) {
				/* a bare Wii Remote (+ Nunchuk): never a pad; a light gun in gun games, upright buttons in the menus */
				type = 0;
				gun_feed_remote(ch, &ks);
				vpad_hold_raw |= gun_remote_menu_bits(ks.hold);
			} else if (ext == WPAD_EXT_PRO_CONTROLLER) {
				type = 1;
				for (i = 0; i < sizeof(pro_vpad) / sizeof(pro_vpad[0]); i++)
					if (ks.pro.hold & pro_vpad[i].pro)
						bits |= pro_vpad[i].vpad;
				add_player(channel_player(ch), bits, ks.pro.leftStick.x, ks.pro.leftStick.y, ks.pro.rightStick.x,
					   ks.pro.rightStick.y);
			} else if (ext == WPAD_EXT_CLASSIC || ext == WPAD_EXT_MPLUS_CLASSIC) {
				type = 2;
				for (i = 0; i < sizeof(classic_vpad) / sizeof(classic_vpad[0]); i++)
					if (ks.classic.hold & classic_vpad[i].cl)
						bits |= classic_vpad[i].vpad;
				add_player(channel_player(ch), bits, ks.classic.leftStick.x, ks.classic.leftStick.y,
					   ks.classic.rightStick.x, ks.classic.rightStick.y);
			} else
				type = 3;
		}
		if (type != 0)
			gun_feed_remote_gone(ch);	/* no bare Remote on this channel (gone, or another extension) */
		vpad_hold_raw |= bits;
		gun_feed_pad_start(!!(bits & VPAD_BUTTON_PLUS));
		if (type != chan_type[ch]) {
			if (type == 1 || type == 2)
				plog("controllers: channel %u %s Controller (ext 0x%x, player %u)", ch + 1, type == 1 ? "Pro" : "Classic",
				     ext & 0xff, channel_player(ch) + 1);
			else if (type >= 0 || chan_type[ch] >= 0)
				plog("controllers: channel %u %s (ext 0x%x)", ch + 1,
				     type == 0 ? "Wii Remote (pointer / light gun, not a pad)" : type == 3 ? "other extension (not used)" : "gone",
				     ext & 0xff);
			chan_type[ch] = type;
		}
	}
	script_feed();
	gun_end();
	if ((vpad_hold_raw & (VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS)) == (VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS))
		quit_hold++;
	else
		quit_hold = 0;
}

/* the menus' buttons: every controller (+ the test script in diag builds), the left sticks as the d-pad */
uint32_t player_poll_ui(void)
{
	static const struct { uint32_t vpad, ui; } m[] = {
		{ VPAD_BUTTON_UP, UI_B_UP }, { VPAD_BUTTON_DOWN, UI_B_DOWN }, { VPAD_BUTTON_LEFT, UI_B_LEFT },
		{ VPAD_BUTTON_RIGHT, UI_B_RIGHT }, { VPAD_BUTTON_A, UI_B_A }, { VPAD_BUTTON_B, UI_B_B }, { VPAD_BUTTON_X, UI_B_X },
		{ VPAD_BUTTON_Y, UI_B_Y }, { VPAD_BUTTON_L, UI_B_L }, { VPAD_BUTTON_R, UI_B_R }, { VPAD_BUTTON_ZL, UI_B_ZL },
		{ VPAD_BUTTON_ZR, UI_B_ZR }, { VPAD_BUTTON_PLUS, UI_B_PLUS }, { VPAD_BUTTON_MINUS, UI_B_MINUS },
		{ VPAD_BUTTON_HOME, UI_B_HOME },
	};
	uint32_t b = 0;
	unsigned i, p;
	read_pads();
	for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
		if (vpad_hold_raw & m[i].vpad)
			b |= m[i].ui;
	for (p = 0; p < PLAYERS; p++) {
		if (pad_axis_p[p][0][1] < -16000)
			b |= UI_B_UP;
		if (pad_axis_p[p][0][1] > 16000)
			b |= UI_B_DOWN;
		if (pad_axis_p[p][0][0] < -16000)
			b |= UI_B_LEFT;
		if (pad_axis_p[p][0][0] > 16000)
			b |= UI_B_RIGHT;
	}
	return b;
}

static void input_poll(void) {}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	if (port >= PLAYERS)
		return 0;
	if (device == RETRO_DEVICE_JOYPAD) {
		if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
			return (int16_t)pad_bits_p[port];
		return (pad_bits_p[port] >> id) & 1;
	}
	if (device == RETRO_DEVICE_ANALOG && index < 2 && id < 2)
		return pad_axis_p[port][index][id];
	if (device == RETRO_DEVICE_LIGHTGUN)
		return gun_state(port, id);
	return 0;
}

/* ---- rumble: the core's DualShock motors (SET_RUMBLE_STATE) on the player's controllers ----
 * GamePad (player 1): VPADControlMotor plays a 120 Hz bit pattern of up to 1 s, so a running motor is renewed
 * every half second. Pro Controller: WPADControlMotor on/off. Classic Controllers have no motor. */
static uint16_t rumble_strength[PLAYERS][2];	/* [player][strong, weak] from the core */
static int rumble_on[PLAYERS], rumble_left[PLAYERS];
static unsigned rumble_changes;

static bool set_rumble_state(unsigned port, enum retro_rumble_effect effect, uint16_t strength)
{
	if (port >= PLAYERS || effect > RETRO_RUMBLE_WEAK)
		return false;
	rumble_strength[port][effect] = strength;
	return true;
}

static void motors(unsigned p, int on)
{
	static const uint8_t pattern[15] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
					     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	unsigned ch;
	if (p == 0) {
		if (on)
			VPADControlMotor(VPAD_CHAN_0, pattern, 120);
		else
			VPADStopMotor(VPAD_CHAN_0);
	}
	for (ch = 0; ch < 4; ch++)
		if (channel_player(ch) == p && chan_type[ch] == 1)
			WPADControlMotor((WPADChan)ch, on);
}

/* each frame, and with stop=1 when the game pauses or ends */
static void rumble_update(int stop)
{
	unsigned p;
	for (p = 0; p < PLAYERS; p++) {
		int on = !stop && cfg_rumble && (rumble_strength[p][0] > 0x2000 || rumble_strength[p][1] > 0x2000);
		if (on != rumble_on[p]) {
			motors(p, on);
			rumble_on[p] = on;
			rumble_left[p] = 30;
			if (++rumble_changes <= 20 || stop)
				plog("rumble: player %u %s", p + 1, on ? "on" : "off");
		} else if (on && --rumble_left[p] <= 0) {
			motors(p, 1);	/* renew the GamePad's 1 s pattern */
			rumble_left[p] = 30;
		}
	}
}

/* ---- game list ---- */
char games[MAX_GAMES][300], names[MAX_GAMES][256];
int n_games;

static int is_game(const char *n)
{
	const char *e = strrchr(n, '.');
	return e && (!strcasecmp(e, ".cue") || !strcasecmp(e, ".chd") || !strcasecmp(e, ".pbp") || !strcasecmp(e, ".iso") ||
		     !strcasecmp(e, ".exe") || !strcasecmp(e, ".m3u") || !strcasecmp(e, ".ccd"));
}

/* games in <dir> and one level of subfolders (cue + bin folders) */
static void scan(const char *dir, int depth)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d)
		return;
	while ((e = readdir(d))) {
		static int full_logged;
		char p[300];
		struct stat st;
		if (e->d_name[0] == '.')
			continue;
		if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p)) {
			plog("games: path too long, skipped: %s/%s", dir, e->d_name);
			continue;
		}
		if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
			if (depth == 0)
				scan(p, 1);
		} else if (is_game(e->d_name)) {
			if (n_games >= MAX_GAMES) {
				if (!full_logged++)
					plog("games: only the first %d are listed", MAX_GAMES);
				break;
			}
			if (snprintf(names[n_games], sizeof(names[0]), "%s", e->d_name) >= (int)sizeof(names[0])) {
				plog("games: name too long, skipped: %s", p);
				continue;
			}
			snprintf(games[n_games], sizeof(games[0]), "%s", p);
			n_games++;
		}
	}
	closedir(d);
}

/* the core calls exit() when it can't start: return to the menu through ProcUI instead of hanging */
static volatile int clean_exit;
static void exit_handler(void)
{
	if (clean_exit)
		return;
	clean_exit = 1;
	plog("EXIT: the core called exit(), returning to the menu");
#ifdef WIIU_DIAG
	plog("CEMU_RUN_DONE");
#endif
	SYSLaunchMenu();
	while (WHBProcIsRunning())
		OSSleepTicks(OSMillisecondsToTicks(100));
	WHBProcShutdown();
}

extern int gpu_dual_unai __attribute__((weak));
extern int gpu_async_flip_mode __attribute__((weak));

/* ---- save states: saves/<game file name>.state (slot 1), .state2 .. .state4; hold - and press L / R: slot 1 ---- */
static char state_base[400];

static void state_path(int slot, char *out, size_t n)
{
	if (slot <= 1)
		snprintf(out, n, "%s.state", state_base);
	else
		snprintf(out, n, "%s.state%d", state_base, slot);
}

int state_slot_used(int slot)
{
	char p[420];
	struct stat st;
	state_path(slot, p, sizeof(p));
	return stat(p, &st) == 0 && st.st_size > 0;
}

/* written to <state>.new, then renamed over the old state, so a failed write keeps the old one */
int state_save_slot(int slot)
{
	size_t n = retro_serialize_size();
	void *buf = n ? malloc(n) : NULL;
	char p[420], tmp[424];
	FILE *f = NULL;
	int ok;
	state_path(slot, p, sizeof(p));
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	ok = buf && retro_serialize(buf, n) && (f = fopen(tmp, "wb")) && fwrite(buf, 1, n, f) == n;
	if (f && fclose(f))
		ok = 0;
	free(buf);
	if (!ok) {
		if (f)
			remove(tmp);
		plog("state save FAILED: %s (%u bytes)", p, (unsigned)n);
		return 0;
	}
	remove(p);	/* rename doesn't replace a file on FAT */
	if (rename(tmp, p)) {
		plog("state save FAILED: rename to %s", p);
		return 0;
	}
	plog("state saved: %s (%u bytes)", p, (unsigned)n);
	return 1;
}

int state_load_slot(int slot)
{
	size_t n = retro_serialize_size();
	void *buf = n ? malloc(n) : NULL;
	char p[420];
	FILE *f;
	state_path(slot, p, sizeof(p));
	f = fopen(p, "rb");
	if (!buf || !f || fread(buf, 1, n, f) != n || !retro_unserialize(buf, n)) {
		plog("state load FAILED: %s", p);
		if (f)
			fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);
	free(buf);
	plog("state loaded: %s", p);
	return 1;
}

#ifdef WIIU_DIAG
/* diag builds: a "play" line every 10 s (frames, fps, the audio queue) */
static OSTime t_win;
static uint32_t win_frames;
static void play_stats_reset(void)
{
	t_win = OSGetSystemTime();
	win_frames = 0;
}

static void play_stats_frame(int frames)
{
	win_frames++;
	if (OSTicksToMilliseconds(OSGetSystemTime() - t_win) >= 10000) {
		char st[300] = "";
		double secs = OSTicksToMicroseconds(OSGetSystemTime() - t_win) / 1e6;
		if (audio_ready)
			audio_ax_stats(st, sizeof(st));
		plog("play f=%d fps=%.2f%s", frames, win_frames / secs, st);
		play_stats_reset();
	}
}
#else
#define play_stats_reset() do { } while (0)
#define play_stats_frame(frames_) ((void)(frames_))
#endif

int main(int argc, char **argv)
{
	struct retro_game_info gi;
	struct retro_system_av_info av;
	int g, ok, frames = 0, gx2 = 0;
	uint32_t prev_hold = 0;
	(void)argc;
	(void)argv;

	WHBProcInit();
	WHBLogCafeInit();
#ifdef WIIU_DIAG
	WHBLogUdpInit();
#endif
	t_start = OSGetSystemTime();
	atexit(exit_handler);
	WPADInit();
	KPADInit();
	WPADEnableURCC(TRUE);		/* Pro Controllers */
	WPADEnableWiiRemote(TRUE);	/* Wii Remotes, for their Classic Controllers */
	mkdir(HOME_DIR, 0777);
	mkdir(HOME_DIR "/games", 0777);
	mkdir(sys_dir, 0777);
	mkdir(save_dir, 0777);
	read_config();
	settings_load_global();
#ifdef WIIU_DIAG
	if (cfg_test_input[0])
		load_test_input(cfg_test_input);
#endif
	if (cfg_snap < 0)
		cfg_snap = !cfg_zc;	/* zero-copy draws from VRAM itself; snapshot flips are for the copy path */
	plog("pcsx_player start: build=%s gpu=%s flip=%d pad1=%x snap=%d defer=%d zc=%d filter=%s zcs=%d fsraw=%d preload=%d", PLAYER_VERSION,
	     cfg_unai ? "unai" : "peops", cfg_flip, cfg_pad[0], cfg_snap, cfg_defer, cfg_zc, present_filter_name(present_filter), present_zc_single, wiiu_fsraw_on,
	     &pcsxr_wiiu_cd_preload ? pcsxr_wiiu_cd_preload : -1);

	scan(HOME_DIR "/games", 0);
#ifdef WIIU_DIAG
	scan(TEST_GAMES, 0);
#endif
	plog("%d games", n_games);

	/* the core first (its options feed the settings pages), then GX2 (the launcher draws on it) */
	if (cfg_flip != 0 && cfg_flip != 3) {
		plog("flip=%d unsupported (0 or 3), using 0", cfg_flip);
		cfg_flip = 0;
	}
	if (&gpu_async_flip_mode)
		gpu_async_flip_mode = cfg_flip;
	retro_set_environment(environment);
	retro_set_video_refresh(video_refresh);
	retro_set_audio_sample(audio_sample);
	retro_set_audio_sample_batch(audio_batch);
	retro_set_input_poll(input_poll);
	retro_set_input_state(input_state);
	retro_init();
	if (!n_opts)
		apply_our_options();	/* the core didn't announce its options: ours only */
	plog("core options: %d (%s)", n_opts, core_opt_defs ? "v2 descriptions" : "no descriptions");

	/* HOME opens our menu (player_menu.c); the system HOME overlay would need GX2 released from the present thread
	 * (core 0) while ProcUI calls back on this one */
	OSEnableHomeButtonMenu(FALSE);
	gx2 = present_thread_start(0);
	plog("present: GX2 thread on core 0 %s", gx2 ? "up" : "FAILED");
	plog("present: GPU copy self-test %s", present_gpu_copy_selftest < 0 ? "not run" :
	     present_gpu_copy_selftest ? "ok" : "FAILED (CPU copy at flip)");
	audio_ready = audio_ax_init();
	audio_ax_pace = 1;	/* the audio clock paces the emulation */
	plog("audio: AX %s", audio_ready ? "up, pacing by the audio clock" : "FAILED (no sound, no pacing)");

#ifdef WIIU_DIAG
	g = menu_autostart(cfg_autostart, cfg_autostart_name);
	if (g < 0)
#endif
	g = menu_launcher();
	if (g < 0)
		goto unload;
	plog("game: %s (%d disc%s)", games[g], game_disc_count(g), game_disc_count(g) == 1 ? "" : "s");
	settings_load_game(g);
	if (&gpu_dual_unai)
		gpu_dual_unai = cfg_unai;	/* the renderer is chosen when the game loads (renderer_dual.c) */

	memset(&gi, 0, sizeof(gi));
	gi.path = games[g];
	ok = retro_load_game(&gi);
	plog("load %s: %s", gi.path, ok ? "OK" : "FAILED");
	if (!ok)
		goto unload;
	game_loaded = 1;
	{
		unsigned p;
		for (p = 0; p < PLAYERS; p++)
			retro_set_controller_port_device(p, cfg_pad[p]);
		plog("controllers: players 1-4 0x%x 0x%x 0x%x 0x%x, %s, rumble %s", cfg_pad[0], cfg_pad[1], cfg_pad[2], cfg_pad[3],
		     cfg_padmap ? "GamePad alone is player 1" : "GamePad and controller 1 are player 1", cfg_rumble ? "on" : "off");
		gun_start(CdromId, cfg_pad);	/* gun games: light guns on ports 1-2 for this game only */
	}
	discs_setup(g);
	if (cfg_split && gpulib_split)
		plog("split rendering: %s", gpulib_split(1) ? "on" : "not possible");
	retro_get_system_av_info(&av);
	pl_vout_raw_cb = gx2 ? raw_vout : NULL;
	if (&gpu_async_snap_cb)
		gpu_async_snap_cb = snap_exec;
	if (&gpulib_snap_mode)
		gpulib_snap_mode = cfg_snap && gx2 && gpulib_queue_snap;
	if (&lightrec_defer_max)
		lightrec_defer_max = cfg_defer;
	audio_ax_idle = cfg_defer && lightrec_plugin_idle_compile ? player_idle_compile : NULL;
	{
		const char *b = strrchr(games[g], '/');
		snprintf(state_base, sizeof(state_base), "%s/%s", save_dir, b ? b + 1 : games[g]);
	}

	play_stats_reset();
	while (WHBProcIsRunning()) {
		OSTime t0 = OSGetSystemTime();
		read_pads();
		if (quit_hold >= 60) {
			plog("quit combo: returning to the menu (memory cards are flushed)");
			break;
		}
		{
			/* - held + L / R pressed: save / load slot 1, - ZR / ZL / Y: filter, dithering (edge-triggered);
			 * HOME: the menu */
			uint32_t now = vpad_hold_raw, pressed = now & ~prev_hold;
			prev_hold = now;
			if (pressed & VPAD_BUTTON_HOME) {
				rumble_update(1);
				if (menu_ingame())
					break;
				read_pads();
				prev_hold = vpad_hold_raw;	/* the button that closed the menu is not a game press */
				/* no audio_ax_reset() here: the voices restart when the queue refills (a reset here crashed the
				 * later shutdown) */
				play_stats_reset();
				continue;
			}
			if ((now & VPAD_BUTTON_MINUS) && (pressed & VPAD_BUTTON_L))
				state_save_slot(1);
			if ((now & VPAD_BUTTON_MINUS) && (pressed & VPAD_BUTTON_R))
				state_load_slot(1);
			if ((now & VPAD_BUTTON_MINUS) && (pressed & VPAD_BUTTON_ZR))
				filter_step(1);
			if ((now & VPAD_BUTTON_MINUS) && (pressed & VPAD_BUTTON_ZL))
				filter_step(-1);
			if ((now & VPAD_BUTTON_MINUS) && (pressed & VPAD_BUTTON_Y))
				dither_toggle();
#ifdef WIIU_DIAG
			if (cfg_test_toggle && frames == cfg_test_toggle) {
				filter_step(1);
				dither_toggle();
				plog("FILTER 0 toggle");
			}
			if (cfg_test_rumble && (frames == cfg_test_rumble || frames == cfg_test_rumble + 60)) {
				set_rumble_state(0, RETRO_RUMBLE_STRONG, frames == cfg_test_rumble ? 0xffff : 0);
				plog("test_rumble: %s", frames == cfg_test_rumble ? "strong on" : "off");
			}
			if (cfg_test_save && frames == cfg_test_save)
				state_save_slot(1);
			if (cfg_test_load && frames == cfg_test_load)
				state_load_slot(1);
#endif
		}
#ifdef WIIU_DIAG
		if (cfg_test_hold && frames >= cfg_test_hold) {
			int k;
			plog("test_hold: frame %d held", frames);
			for (k = 0; k < PRESENT_FILTERS; k++) {
				present_filter_set(k);
				plog("FILTER %d %s", k, present_filter_name(k));
				OSSleepTicks(OSMillisecondsToTicks(cfg_test_filter_ms));
			}
			break;
		}
#endif
		discs_tick();
		frame_raw = 0;
		if (&lightrec_frame_compiles)
			lightrec_frame_compiles = 0;
		retro_run();
		frames++;
		rumble_update(0);
		if (!audio_ready && av.timing.fps > 0) {
			/* no AX: pace by the clock */
			OSTime due = t0 + OSMicrosecondsToTicks((uint64_t)(1e6 / av.timing.fps));
			OSTime n = OSGetSystemTime();
			if (due > n)
				OSSleepTicks(due - n);
		}
		play_stats_frame(frames);
#ifdef WIIU_DIAG
		if (cfg_exit_frames && frames >= cfg_exit_frames) {
			plog("exit_frames reached");
			break;
		}
#endif
	}
	rumble_update(1);
	gun_stop();
	pl_vout_raw_cb = NULL;
	if (&gpulib_snap_mode)
		gpulib_snap_mode = 0;
	retro_unload_game();	/* memory cards are written by the core as the game saves; this flushes the rest */
	game_loaded = 0;
unload:
	retro_deinit();
	clean_exit = 1;
#ifdef WIIU_DIAG
	plog("CEMU_RUN_DONE");
#endif
	if (audio_ready)
		audio_ax_shutdown();
	SYSLaunchMenu();
	while (WHBProcIsRunning())
		OSSleepTicks(OSMillisecondsToTicks(100));
	if (gx2)
		present_thread_exit();
#ifdef WIIU_DIAG
	WHBLogUdpDeinit();
#endif
	WHBLogCafeDeinit();
	WHBProcShutdown();
	return 0;
}
