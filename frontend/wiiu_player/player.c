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
 * config.txt keys and the diag builds' test keys: player_config.c. Input and rumble: player_input.c.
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
extern int gpu_dual_unai __attribute__((weak));	/* renderer_dual.c: unai or peops for the next game */
extern int gpu_async_flip_mode __attribute__((weak));	/* gpu_async.c: flip=0|3 */
/* disc image reads (config keys fsraw=, preload=; see player_config.c) */
#include "fsraw_wiiu.h"
extern int pcsxr_wiiu_cd_preload __attribute__((weak));
#ifdef WIIU_DIAG
extern int gpulib_xfer_batch __attribute__((weak));	/* xferbatch=1, experimental (gpu.c) */
#endif
int game_loaded;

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
		return;	/* the raw path took it, or a dupe */
	if (pixfmt == RETRO_PIXEL_FORMAT_RGB565)
		present_submit_rgb565(data, w, h, pitch);
}

extern int (*pl_vout_raw_cb)(const void *vram, int vram_ofs, int w, int h, int sstride);
/* snap=1: flips go into the GPU thread's command stream (gpu.c gpulib_queue_snap) and are taken there */
extern int gpulib_snap_mode __attribute__((weak)), gpulib_snap_flip __attribute__((weak));
extern int gpulib_queue_snap(int ofs, int w, int h, int sstride, int flags) __attribute__((weak));
extern void gpulib_sync(void) __attribute__((weak));
extern void (*gpu_async_snap_cb)(const void *vram, int ofs, int w, int h, int sstride, int flags) __attribute__((weak));

/* copy the flip into a staging slot: on the GPU (the GX2 thread), else on the CPU */
static int take_flip(const void *vram, int vram_ofs, int w, int h, int sstride)
{
	const void *rows;
	int pitch;
	return present_submit_raw_gpu(vram, vram_ofs, w, h, sstride) ||
	       present_submit_raw(vram, vram_ofs, w, h, sstride, &rows, &pitch);
}

static void snap_exec(const void *vram, int ofs, int w, int h, int sstride, int flags)
{
	(void)flags;
	take_flip(vram, ofs, w, h, sstride);
}

static int raw_vout(const void *vram, int vram_ofs, int w, int h, int sstride)
{
	if (cfg_snap && &gpulib_snap_flip && gpulib_snap_flip) {
		if ((vram_ofs & 2047) + w * 2 <= 2048 && gpulib_queue_snap(vram_ofs, w, h, sstride, 0)) {
			frame_raw = 1;
			return 1;
		}
		gpulib_sync();
	}
	if (take_flip(vram, vram_ofs, w, h, sstride)) {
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

/* the chosen game: load it, set up its controllers, discs and renderer, and the save-state name; 0 if it failed */
static int start_game(int g, int gx2, struct retro_system_av_info *av)
{
	struct retro_game_info gi;
	int ok;

	plog("game: %s (%d disc%s)", games[g], game_disc_count(g), game_disc_count(g) == 1 ? "" : "s");
	settings_load_game(g);
	if (&gpu_dual_unai)
		gpu_dual_unai = cfg_unai;	/* the renderer is chosen when the game loads (renderer_dual.c) */

	memset(&gi, 0, sizeof(gi));
	gi.path = games[g];
	ok = retro_load_game(&gi);
	plog("load %s: %s", gi.path, ok ? "OK" : "FAILED");
	if (!ok)
		return 0;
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
	retro_get_system_av_info(av);
	pl_vout_raw_cb = gx2 ? raw_vout : NULL;
	if (&gpu_async_snap_cb)
		gpu_async_snap_cb = snap_exec;
	if (&gpulib_snap_mode)
		gpulib_snap_mode = cfg_snap && gx2 && gpulib_queue_snap;
	if (&lightrec_defer_max)
		lightrec_defer_max = cfg_defer;
#ifdef WIIU_DIAG
	if (&gpulib_xfer_batch)
		gpulib_xfer_batch = cfg_xferbatch;
#endif
	audio_ax_idle = cfg_defer && lightrec_plugin_idle_compile ? player_idle_compile : NULL;
	{
		const char *b = strrchr(games[g], '/');
		snprintf(state_base, sizeof(state_base), "%s/%s", save_dir, b ? b + 1 : games[g]);
	}
	return 1;
}

/* the game loop until quit (combo, menu, or a diag test key), then the game is unloaded */
static void run_game(const struct retro_system_av_info *av)
{
	int frames = 0;
	uint32_t prev_hold = 0;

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
		if (!audio_ready && av->timing.fps > 0) {
			/* no AX: pace by the clock */
			OSTime due = t0 + OSMicrosecondsToTicks((uint64_t)(1e6 / av->timing.fps));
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
}

int main(int argc, char **argv)
{
	struct retro_system_av_info av;
	int g, gx2 = 0;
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
	plog("pcsx_player start: build=%s gpu=%s flip=%d pad1=%x snap=%d defer=%d filter=%s fsraw=%d preload=%d", PLAYER_VERSION,
	     cfg_unai ? "unai" : "peops", cfg_flip, cfg_pad[0], cfg_snap, cfg_defer, present_filter_name(present_filter), wiiu_fsraw_on,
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
	if (!start_game(g, gx2, &av))
		goto unload;
	run_game(&av);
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
	present_thread_exit();	/* returns at once if the GX2 thread was never created */
#ifdef WIIU_DIAG
	WHBLogUdpDeinit();
#endif
	WHBLogCafeDeinit();
	WHBProcShutdown();
	return 0;
}
