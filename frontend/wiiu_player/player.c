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
 * Files: sd:/wiiu/pcsx/ games/ (cue/chd/pbp/iso/exe/m3u/ccd, one level of subfolders; also sd:/wiiu/pcsx_bench/games),
 * saves/ (memory cards per game serial, save states), system/ (BIOS: scph*.bin, optional; HLE otherwise),
 * settings.txt and gamecfg/<game>.txt (written by the settings pages), config.txt, last.txt. A wuhb can bundle
 * fs:/vol/content/player-defaults.txt (read before config.txt).
 * Controls: positions as on a PS1 pad (B Cross, A Circle, Y Square, X Triangle), L/R L1/R1, ZL/ZR L2/R2,
 * + Start, - Select, sticks and stick clicks. GamePad or Pro Controller. HOME: the menu (resume, save / load state
 * slots 1-4, disc, settings for this game / all games, reset, quit). Hold - and + for 1 s: quit (memory cards are
 * flushed). Hold - and press L: save a state (slot 1, saves/<game>.state); hold - and press R: load it.
 * Hold - and press ZR / ZL: next / previous display filter; hold - and press Y: PS1 dithering on/off (shown for 2 s).
 *
 * config.txt (key=value):
 *   opt.<core option>=<value>; gpu=unai|peops; analog=1 (DualShock); filter=bilinear|nearest|dedither|xbr|xbr_hi|raa
 *   flip=0|3 (default 3: delayed flip), defer=<n> (deferred JIT compiles per frame, default 5), split=1 (unai on two
 *   GPU threads), snap=1 (flips taken on the GPU thread), gpucopy=0 (CPU copy at flip), zc=1 (zero-copy present),
 *   zcs=0|1 (with zc=1: copy single-buffered flips, default 1), fsraw=0|1 (default 1: disc reads below Aroma's FS
 *   hooks), preload=1 (whole disc image in RAM at load)
 * tests: autostart=<n> (launcher index, 1-based), autostart_name=<text> (first game whose name contains it),
 *   test_input=<file> (scripted buttons and "shot" points, one tick per frame / menu step; see read_pads),
 *   exit_frames=<n> (then quit; logs CEMU_RUN_DONE), test_save=<frame> / test_load=<frame> (save / load a state),
 *   test_hold=<n> (stop at frame n, show it with each filter for test_filter_ms, default 4000, logging
 *   "FILTER <k> <name>"; then quit), test_toggle=<n> (at frame n, step the filter and toggle dithering as the
 *   combos do, logs "FILTER 0 toggle")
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
#include <whb/log_udp.h>
#include <whb/proc.h>
#include "present_gx2.h"
#include "audio_ax.h"
#include "player_int.h"
#include "ui/ui.h"

#ifndef BENCH_BUILD
#define BENCH_BUILD "dev"
#endif
#define TEST_GAMES "fs:/vol/external01/wiiu/pcsx_bench/games"

/* ---- log: UDP + Cafe, tagged like the bench so the shared log can be filtered ---- */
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

/* the logger symbol pcsx_prof.c and fsraw_wiiu.c call */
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
static int cfg_defer = 5, cfg_snap, cfg_flip = 3, cfg_autostart = 0, cfg_exit_frames = 0;
int cfg_unai = 1;
unsigned cfg_pad1 = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);	/* analog=1 or the Controls page: DualShock */
int game_loaded;
static char cfg_test_input[300], cfg_autostart_name[100];	/* test_input=<file>: scripted buttons and screenshots, see read_pads */
static int cfg_test_save = 0, cfg_test_load = 0;	/* test: save a state at frame N, load it at frame M */
static int cfg_test_hold = 0, cfg_test_filter_ms = 4000, cfg_test_toggle = 0;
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
			cfg_pad1 = atoi(eq) ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1) : RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);
		else if (!strcmp(buf, "autostart"))
			cfg_autostart = atoi(eq);
		else if (!strcmp(buf, "exit_frames"))
			cfg_exit_frames = atoi(eq);
		else if (!strcmp(buf, "test_save"))
			cfg_test_save = atoi(eq);
		else if (!strcmp(buf, "filter"))
			present_filter = present_filter_parse(eq);
		else if (!strcmp(buf, "test_hold"))
			cfg_test_hold = atoi(eq);
		else if (!strcmp(buf, "test_filter_ms"))
			cfg_test_filter_ms = atoi(eq);
		else if (!strcmp(buf, "test_toggle"))
			cfg_test_toggle = atoi(eq);
		else if (!strcmp(buf, "test_load"))
			cfg_test_load = atoi(eq);
		else if (!strcmp(buf, "autostart_name"))
			snprintf(cfg_autostart_name, sizeof(cfg_autostart_name), "%s", eq);
		else if (!strcmp(buf, "test_input"))
			snprintf(cfg_test_input, sizeof(cfg_test_input), "%s", eq);
		else if (!strncmp(buf, "opt.", 4) && n_overrides < MAX_OPTS) {
			snprintf(cfg_overrides[n_overrides][0], 64, "%s", buf + 4);
			snprintf(cfg_overrides[n_overrides][1], 64, "%s", eq);
			n_overrides++;
		}
	}
	fclose(f);
}

/* the app's own defaults (a wuhb can bundle them), then the card's config.txt */
static void read_config(void)
{
	read_config_file("fs:/vol/content/player-defaults.txt");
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

/* ---- input: GamePad + Pro Controller on channel 0, OR-ed ---- */
static uint32_t pad_bits;		/* RETRO_DEVICE_ID_JOYPAD_* bits */
static int16_t pad_axis[2][2];		/* [stick][x,y] */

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
static const struct map pro_map[] = {
	{ WPAD_PRO_BUTTON_B, RETRO_DEVICE_ID_JOYPAD_B }, { WPAD_PRO_BUTTON_A, RETRO_DEVICE_ID_JOYPAD_A },
	{ WPAD_PRO_BUTTON_Y, RETRO_DEVICE_ID_JOYPAD_Y }, { WPAD_PRO_BUTTON_X, RETRO_DEVICE_ID_JOYPAD_X },
	{ WPAD_PRO_BUTTON_UP, RETRO_DEVICE_ID_JOYPAD_UP }, { WPAD_PRO_BUTTON_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN },
	{ WPAD_PRO_BUTTON_LEFT, RETRO_DEVICE_ID_JOYPAD_LEFT }, { WPAD_PRO_BUTTON_RIGHT, RETRO_DEVICE_ID_JOYPAD_RIGHT },
	{ WPAD_PRO_BUTTON_L, RETRO_DEVICE_ID_JOYPAD_L }, { WPAD_PRO_BUTTON_R, RETRO_DEVICE_ID_JOYPAD_R },
	{ WPAD_PRO_BUTTON_ZL, RETRO_DEVICE_ID_JOYPAD_L2 }, { WPAD_PRO_BUTTON_ZR, RETRO_DEVICE_ID_JOYPAD_R2 },
	{ WPAD_PRO_BUTTON_STICK_L, RETRO_DEVICE_ID_JOYPAD_L3 }, { WPAD_PRO_BUTTON_STICK_R, RETRO_DEVICE_ID_JOYPAD_R3 },
	{ WPAD_PRO_BUTTON_PLUS, RETRO_DEVICE_ID_JOYPAD_START }, { WPAD_PRO_BUTTON_MINUS, RETRO_DEVICE_ID_JOYPAD_SELECT },
	{ 0, 0 } };

static int16_t axis(float v)
{
	int x = (int)(v * 32767.0f);
	return x > 32767 ? 32767 : x < -32767 ? -32767 : (int16_t)x;
}

static int quit_hold;	/* frames - and + have been held together */
static uint32_t vpad_hold_raw;

/* test_input=<file>: a button script for Cemu tests, one tick per read_pads (in game and in the menus):
 *   <tick> <ticks held> <button>[+<button>...]   (a b x y up down left right l r zl zr plus minus home)
 *   <tick> shot <name>                           (logs "SHOT <name>": the test driver takes a screenshot) */
#define SCRIPT_MAX 256
static struct { uint32_t tick, len, bits; char shot[40]; } script[SCRIPT_MAX];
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
		for (tok = strtok_r(what, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
			unsigned i;
			for (i = 0; i < sizeof(script_buttons) / sizeof(script_buttons[0]); i++)
				if (!strcmp(tok, script_buttons[i].name))
					script[n_script].bits |= script_buttons[i].bit;
		}
		n_script++;
	}
	fclose(f);
	plog("test_input: %d lines from %s", n_script, path);
}

static uint32_t script_bits(uint32_t t)
{
	uint32_t b = 0;
	int i;
	for (i = 0; i < n_script; i++) {
		if (script[i].shot[0]) {
			if (script[i].tick == t) {
				plog("SHOT %s", script[i].shot);
				OSSleepTicks(OSMillisecondsToTicks(2500));	/* hold still while the driver grabs the screen */
			}
		} else if (t >= script[i].tick && t < script[i].tick + script[i].len)
			b |= script[i].bits;
	}
	return b;
}

/* every Pro Controller button as its GamePad bit, for the combos and the menus */
static const struct { uint32_t pro, vpad; } pro_vpad[] = {
	{ WPAD_PRO_BUTTON_A, VPAD_BUTTON_A }, { WPAD_PRO_BUTTON_B, VPAD_BUTTON_B }, { WPAD_PRO_BUTTON_X, VPAD_BUTTON_X },
	{ WPAD_PRO_BUTTON_Y, VPAD_BUTTON_Y }, { WPAD_PRO_BUTTON_UP, VPAD_BUTTON_UP }, { WPAD_PRO_BUTTON_DOWN, VPAD_BUTTON_DOWN },
	{ WPAD_PRO_BUTTON_LEFT, VPAD_BUTTON_LEFT }, { WPAD_PRO_BUTTON_RIGHT, VPAD_BUTTON_RIGHT },
	{ WPAD_PRO_BUTTON_L, VPAD_BUTTON_L }, { WPAD_PRO_BUTTON_R, VPAD_BUTTON_R }, { WPAD_PRO_TRIGGER_ZL, VPAD_BUTTON_ZL },
	{ WPAD_PRO_TRIGGER_ZR, VPAD_BUTTON_ZR }, { WPAD_PRO_BUTTON_PLUS, VPAD_BUTTON_PLUS },
	{ WPAD_PRO_BUTTON_MINUS, VPAD_BUTTON_MINUS }, { WPAD_PRO_BUTTON_HOME, VPAD_BUTTON_HOME },
};

static void read_pads(void)
{
	VPADStatus vs;
	VPADReadError ve;
	KPADStatus ks;
	KPADError ke = KPAD_ERROR_OK;
	const struct map *m;
	pad_bits = 0;
	memset(pad_axis, 0, sizeof(pad_axis));
	vpad_hold_raw = 0;
	if (VPADRead(VPAD_CHAN_0, &vs, 1, &ve) == 1 && ve == VPAD_READ_SUCCESS) {
		vpad_hold_raw = vs.hold;
		for (m = vpad_map; m->from; m++)
			if (vs.hold & m->from)
				pad_bits |= 1u << m->to;
		pad_axis[0][0] = axis(vs.leftStick.x);
		pad_axis[0][1] = axis(-vs.leftStick.y);
		pad_axis[1][0] = axis(vs.rightStick.x);
		pad_axis[1][1] = axis(-vs.rightStick.y);
	}
	if (KPADReadEx(WPAD_CHAN_0, &ks, 1, &ke) == 1 && ke == KPAD_ERROR_OK && ks.extensionType == WPAD_EXT_PRO_CONTROLLER) {
		for (m = pro_map; m->from; m++)
			if (ks.pro.hold & m->from)
				pad_bits |= 1u << m->to;
		{	/* the combos and the menus look at GamePad bits */
			unsigned i;
			for (i = 0; i < sizeof(pro_vpad) / sizeof(pro_vpad[0]); i++)
				if (ks.pro.hold & pro_vpad[i].pro)
					vpad_hold_raw |= pro_vpad[i].vpad;
		}
		if (!pad_axis[0][0] && !pad_axis[0][1]) {
			pad_axis[0][0] = axis(ks.pro.leftStick.x);
			pad_axis[0][1] = axis(-ks.pro.leftStick.y);
		}
		if (!pad_axis[1][0] && !pad_axis[1][1]) {
			pad_axis[1][0] = axis(ks.pro.rightStick.x);
			pad_axis[1][1] = axis(-ks.pro.rightStick.y);
		}
	}
	if (n_script) {
		uint32_t s = script_bits(input_tick);
		vpad_hold_raw |= s;
		for (m = vpad_map; m->from; m++)
			if (s & m->from)
				pad_bits |= 1u << m->to;
	}
	input_tick++;
	if ((vpad_hold_raw & (VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS)) == (VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS))
		quit_hold++;
	else
		quit_hold = 0;
}

/* the menus' buttons: GamePad + Pro Controller (+ script), the left stick as the d-pad */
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
	unsigned i;
	read_pads();
	for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
		if (vpad_hold_raw & m[i].vpad)
			b |= m[i].ui;
	if (pad_axis[0][1] < -16000)
		b |= UI_B_UP;
	if (pad_axis[0][1] > 16000)
		b |= UI_B_DOWN;
	if (pad_axis[0][0] < -16000)
		b |= UI_B_LEFT;
	if (pad_axis[0][0] > 16000)
		b |= UI_B_RIGHT;
	return b;
}

static void input_poll(void) {}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	if (port != 0)
		return 0;
	if (device == RETRO_DEVICE_JOYPAD) {
		if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
			return (int16_t)pad_bits;
		return (pad_bits >> id) & 1;
	}
	if (device == RETRO_DEVICE_ANALOG && index < 2 && id < 2)
		return pad_axis[index][id];
	return 0;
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
	plog("CEMU_RUN_DONE");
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

int main(int argc, char **argv)
{
	struct retro_game_info gi;
	struct retro_system_av_info av;
	int g, ok, frames = 0, gx2 = 0;
	OSTime t_win;
	uint32_t win_frames = 0, prev_hold = 0;
	(void)argc;
	(void)argv;

	WHBProcInit();
	WHBLogCafeInit();
	WHBLogUdpInit();
	t_start = OSGetSystemTime();
	atexit(exit_handler);
	WPADInit();
	KPADInit();
	mkdir(HOME_DIR, 0777);
	mkdir(HOME_DIR "/games", 0777);
	mkdir(sys_dir, 0777);
	mkdir(save_dir, 0777);
	read_config();
	settings_load_global();
	if (cfg_test_input[0])
		load_test_input(cfg_test_input);
	plog("pcsx_player start: build=%s gpu=%s flip=%d pad1=%x snap=%d defer=%d zc=%d filter=%s zcs=%d fsraw=%d preload=%d", BENCH_BUILD,
	     cfg_unai ? "unai" : "peops", cfg_flip, cfg_pad1, cfg_snap, cfg_defer, cfg_zc, present_filter_name(present_filter), present_zc_single, wiiu_fsraw_on,
	     &pcsxr_wiiu_cd_preload ? pcsxr_wiiu_cd_preload : -1);

	scan(HOME_DIR "/games", 0);
	scan(TEST_GAMES, 0);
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

	g = menu_launcher(cfg_autostart, cfg_autostart_name);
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
	retro_set_controller_port_device(0, cfg_pad1);
	plog("controller: port 1 device 0x%x", cfg_pad1);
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

	t_win = OSGetSystemTime();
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
				if (menu_ingame())
					break;
				read_pads();
				prev_hold = vpad_hold_raw;	/* the button that closed the menu is not a game press */
				/* no audio_ax_reset() here: the voices restart when the queue refills (a reset here crashed the
				 * later shutdown) */
				t_win = OSGetSystemTime();
				win_frames = 0;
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
			if (cfg_test_toggle && frames == cfg_test_toggle) {
				filter_step(1);
				dither_toggle();
				plog("FILTER 0 toggle");
			}
			if (cfg_test_save && frames == cfg_test_save)
				state_save_slot(1);
			if (cfg_test_load && frames == cfg_test_load)
				state_load_slot(1);
		}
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
		discs_tick();
		frame_raw = 0;
		if (&lightrec_frame_compiles)
			lightrec_frame_compiles = 0;
		retro_run();
		frames++;
		win_frames++;
		if (!audio_ready && av.timing.fps > 0) {
			/* no AX: pace by the clock */
			OSTime due = t0 + OSMicrosecondsToTicks((uint64_t)(1e6 / av.timing.fps));
			OSTime n = OSGetSystemTime();
			if (due > n)
				OSSleepTicks(due - n);
		}
		if (OSTicksToMilliseconds(OSGetSystemTime() - t_win) >= 10000) {
			char st[300] = "";
			double secs = OSTicksToMicroseconds(OSGetSystemTime() - t_win) / 1e6;
			if (audio_ready)
				audio_ax_stats(st, sizeof(st));
			plog("play f=%d fps=%.2f%s", frames, win_frames / secs, st);
			t_win = OSGetSystemTime();
			win_frames = 0;
		}
		if (cfg_exit_frames && frames >= cfg_exit_frames) {
			plog("exit_frames reached");
			break;
		}
	}
	pl_vout_raw_cb = NULL;
	if (&gpulib_snap_mode)
		gpulib_snap_mode = 0;
	retro_unload_game();	/* memory cards are written by the core as the game saves; this flushes the rest */
	game_loaded = 0;
unload:
	retro_deinit();
	clean_exit = 1;
	plog("CEMU_RUN_DONE");
	if (audio_ready)
		audio_ax_shutdown();
	SYSLaunchMenu();
	while (WHBProcIsRunning())
		OSSleepTicks(OSMillisecondsToTicks(100));
	if (gx2)
		present_thread_exit();
	WHBLogUdpDeinit();
	WHBLogCafeDeinit();
	WHBProcShutdown();
	return 0;
}
