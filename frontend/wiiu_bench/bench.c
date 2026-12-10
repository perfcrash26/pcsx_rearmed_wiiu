/*
 * pcsx_bench: a headless libretro frontend for the statically linked PCSX ReARMed core, for performance
 * measurement on Wii U (wut) and a Linux reference build of the same file.
 *
 * Runs the games in list.txt back to back, each for a fixed number of frames with scripted input, and logs:
 *   - RESULT line per game: load time, speed, frame times, video/audio hashes at checkpoints (hashes are over
 *     pixel and sample values, so a big-endian and a little-endian build agree when the emulation agrees)
 *   - stats line every few seconds: speed %, per-core busy % (idle spinners), core profiling buckets
 *   - optional PC samples (config sampler=1), dumped over UDP at the end of each game
 * All lines go over UDP (tag [pcsx]); results.txt on the SD card keeps the RESULT lines.
 *
 * Files under BENCH_DIR (default sd:/wiiu/pcsx_bench):
 *   list.txt    one game per line: label|path[|key=value,...]   path relative to games/ unless absolute
 *               per-game keys: frames=N  input=mash|mash2|none|script:<name> (<name>.txt, see input_state)
 *   config.txt  key=value lines: frames, checkpoints=60,300,..., pace=0/1, sampler=0/1, sampler_hz, autoexit,
 *               opt.<core option>=<value> (passed to the core, e.g. opt.pcsx_rearmed_drc=disabled)
 *   results.txt appended RESULT lines
 * Unknown list keys are logged ("list key ... ignored (unknown)") and otherwise ignored.
 *
 * Files: bench.c (runs, results, list and config parsing, main), bench_stats.c (per-core load, PC sampler, stats
 * lines), bench_diag.c (chaos points, TTY, watchdog, crash handler, heartbeats, breadcrumbs, network wait),
 * bench_io.c (screenshots, GPU-time capture, I/O stress, fstrace); bench.h is their shared internal header.
 * Shared Wii U parts (GX2 present, AX audio, fsraw) are in ../wiiu_common.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <malloc.h>
#include <unistd.h>
#include <sched.h>

#include "libretro.h"
#include "pcsx_prof.h"

#ifndef BENCH_BUILD
#define BENCH_BUILD "dev"
#endif

#include "bench.h"
#ifdef __WIIU__
#include "fsraw_wiiu.h"
#endif


char bench_dir[512] = BENCH_DIR_DEFAULT;
static int net_wait_ms;
static uint32_t net_ip;
static char games_dir[600], sys_dir[600], save_dir[600];
static int default_frames = 1800;
static int checkpoints[MAX_CHECKPOINTS] = { 60, 300, 600, 900, 1200, 1800 };
static int n_checkpoints = 6;
static int present_ready, present_core = -1, auto_exit = 1, stats_secs = 5;
/* hitch_ms=N (prof builds): log each frame whose work (wall time less the audio pacing sleep) is over N ms, with
 * where it went (top buckets, disc waits, JIT invalidations); 0 = off. At most HITCH_LINES lines per run. */
static int hitch_ms = 25;
#define HITCH_LINES 150
int present_on, pace_on, sampler_on, sampler_hz = 1000;
/* battery=1: one list entry per launch (a fresh process for each run); the app relaunches itself for the next
 * entry (SYSRelaunchTitle) and returns to the menu after the last. */
static int battery_mode, battery_relaunch, battery_run, battery_n;
static int prof_default = 1;	/* prof=0|1: runtime profiling switch (instrumented builds) */
static int audio_ready;
int audio_on;	/* audio=1: AX output (audio_ax.c); with pace=1 the audio clock paces */
static int idle_comp;
int pcdump_on;
static int stall_test;
int split_req;	/* split=1: unai over two GPU threads (gpu_async.c split rendering) */
static unsigned comp_max, comp_max_frame, comp_frames_over;   /* JIT compiles: most in one frame, frames over 20 */
/* console cost model of a frame's JIT work (measured: 0.21 ms per compile, ~1.2 us per interpreted block run) */
static double model_max_ms, model_sum_ms;
static unsigned model_max_frame, model_over4, interp_last;
#ifdef __WIIU__
static int bench_idle_compile(void)
{
    return lightrec_plugin_idle_compile(1);
}
#endif
static int vramdump_on;	/* vramdump=1: write the whole VRAM to shots/<label>.vram at the end of the run */
static char opt_key[MAX_OPTS][64], opt_val[MAX_OPTS][64];
static int n_opts;

/* ---- time ---- */

uint64_t now_us(void)
{
#ifdef __WIIU__
    return (uint64_t)OSTicksToMicroseconds(OSGetSystemTime());
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
#endif
}

static uint64_t start_us;

/* Fixed wall clock and rand() so runs are repeatable and both builds agree. */
time_t time(time_t *t)
{
    time_t v = 1527811200;
    if (t)
        *t = v;
    return v;
}

static uint32_t bench_rand_state = 1;
void srand(unsigned seed) { bench_rand_state = seed; }
int rand(void)
{
    bench_rand_state = bench_rand_state * 1103515245u + 12345u;
    return (int)((bench_rand_state >> 1) & 0x7fffffff);
}

/* ---- logging ---- */

#ifdef __WIIU__
/* no network at start: every log line also goes to log.txt on the card (STALL dumps always do) */
static int blog_to_sd;
static OSMutex blog_sd_lock;
#endif

void blog(const char *fmt, ...)
{
    char buf[1400];
    va_list ap;
    uint64_t t = now_us() - start_us;
    int n = snprintf(buf, sizeof(buf), "[pcsx +%u.%03u] ", (unsigned)(t / 1000000), (unsigned)(t / 1000 % 1000));
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
#ifdef __WIIU__
    WHBLogPrint(buf);
    /* STALL/CRASH lines go to UDP only: a file write from the watchdog can lock its own core when a file system call
     * hangs; log=sd still copies every line to log.txt */
    if (blog_to_sd) {
        OSLockMutex(&blog_sd_lock);
        append_line("log.txt", buf);
        OSUnlockMutex(&blog_sd_lock);
    }
#else
    puts(buf);
    fflush(stdout);
#endif
}

void append_line(const char *file, const char *line)
{
    char path[700];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", bench_dir, file);
    f = fopen(path, "a");
    if (!f)
        return;
    fputs(line, f);
    fputc('\n', f);
    fclose(f);
}

static void strip(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = 0;
}


/* ---- per-game state ---- */

enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
const void *last_frame;
unsigned last_w, last_h;
size_t last_pitch;
int frame_no;
static int frames_with_video;
static uint32_t audio_hash;
static uint64_t audio_samples, audio_nonzero;
static int input_mode;   /* 0 none, 1 mash, 2 mash2, 3 script */

/* present=2 with present_core: the core hands over the raw 15-bit VRAM rows (libretro.c pl_vout_raw_cb), which
 * go to the GX2 thread as they are. The video hash is then taken over those rows (little-endian PS1 pixels, mask
 * bit dropped), so it differs from the converted-frame hash but is just as deterministic. */
extern int (*pl_vout_raw_cb)(const void *vram, int vram_ofs, int w, int h, int sstride);
static const uint8_t *raw_rows;
static int raw_w, raw_h, raw_pitch, frame_raw, vid_this_frame;
int last_is_raw;
/* present=3 (zero-copy): GX2 samples VRAM itself, which the GPU thread keeps changing after retro_run returns,
 * so a checkpoint's hash is taken in the callback, at flip time (hash_due), over the same rows as present=2. */
static int hash_due, zhash_ok, zc_flips, zc_fallbacks, zhash_every;   /* zhash_every: validation (Cemu) */
/* shots=1 with raw flips (present=2/3, snap): the displayed rows are copied at the checkpoint flip, when the hash
 * is taken, and the BMP is written from that copy (the 15-bit PS1 pixels), not from last_frame (which only the
 * converted-frame path sets: with raw flips it is a stale boot frame, so the shots came out black) */
static int shots_on;
uint16_t *shot_buf;
int shot_w, shot_h, shot_ok;
static uint32_t zhash;
static uint32_t hash_raw_rows(void);

/* snapshot flips (snap=1): the flip goes into the GPU thread's command stream and is taken there (snap_exec), so
 * the emu thread neither waits for the displayed area to be drawn nor copies it; hashes are then taken on the GPU
 * thread too, and the bench syncs with it before reading one. hostraw=1 (x86): take the raw rows into a host buffer
 * as the GX2 copy path would, so snapshot flips can be checked against flips taken at the emu thread. */
int snap_on;
volatile unsigned snap_queued, snap_drops, snap_syncs;
static volatile unsigned snap_q_total, snap_drop_total, snap_sync_total;
#ifndef __WIIU__
static uint16_t host_fb[512 * 1024];
#endif

/* takes one flip's display: on the emu thread at the flip, or on the GPU thread for a snapshot flip */
static int take_flip(const void *vram, int vram_ofs, int w, int h, int sstride, int same_buf, int draw2disp, int hash)
{
    const void *rows;
    int pitch;
#ifdef __WIIU__
    if (present_on == 3 && present_submit_vram_f(vram, vram_ofs, w, h, sstride, same_buf, draw2disp)) {
        rows = (const uint8_t *)vram + vram_ofs;
        pitch = 2048;
        zc_flips++;
    } else {
        if (present_on == 3)
            zc_fallbacks++;   /* wrapped/interlaced-stride display, single-buffered flip, or no thread: copy path */
        if (present_submit_raw_gpu(vram, vram_ofs, w, h, sstride)) {
            rows = (const uint8_t *)vram + vram_ofs;   /* the GPU copied these rows; hash them in VRAM */
            pitch = 2048;
        } else if (!present_submit_raw(vram, vram_ofs, w, h, sstride, &rows, &pitch))
            return 0;
    }
#else
    int y;
    (void)same_buf;
    (void)draw2disp;
    if ((vram_ofs & 2047) + w * 2 > 2048 || w > 1024 || h > 512)
        return 0;
    for (y = 0; y < h; y++)
        memcpy(host_fb + y * 1024, (const uint8_t *)vram + ((vram_ofs + y * sstride) & 0xfffff), w * 2);
    rows = host_fb;
    pitch = 2048;
#endif
    raw_rows = rows;
    raw_w = w;
    raw_h = h;
    raw_pitch = pitch;
    if (hash) {
        zhash = hash_raw_rows();
        zhash_ok = 1;
        if (shots_on && w <= 1024 && h <= 512 && (shot_buf || (shot_buf = malloc(1024 * 512 * 2)))) {
            int y;
            for (y = 0; y < h; y++)
                memcpy(shot_buf + y * w, (const uint8_t *)rows + y * pitch, w * 2);
            shot_w = w;
            shot_h = h;
            shot_ok = 1;
        }
    }
    return 1;
}

/* GPU thread: a queued flip reached */
static void snap_exec(const void *vram, int ofs, int w, int h, int sstride, int flags)
{
    if (!take_flip(vram, ofs, w, h, sstride, flags & 1, (flags >> 1) & 1, (flags >> 2) & 1)) {
        snap_drops++;
        snap_drop_total++;
    }
}

static int bench_raw_vout(const void *vram, int vram_ofs, int w, int h, int sstride)
{
    int same_buf = gpulib_flip_same_buffer && gpulib_flip_same_buffer();
    int draw2disp = gpulib_draw_to_display && gpulib_draw_to_display();
    if (snap_on && &gpulib_snap_flip && gpulib_snap_flip) {
        if ((vram_ofs & 2047) + w * 2 <= 2048 &&
            gpulib_queue_snap(vram_ofs, w, h, sstride, same_buf | draw2disp << 1 | hash_due << 2)) {
            snap_queued++;
            snap_q_total++;
            frame_raw = 1;
            return 1;
        }
        snap_syncs++;
        snap_sync_total++;   /* can't be queued: wait for the GPU thread, then take it here */
        gpulib_sync();
    }
    if (!take_flip(vram, vram_ofs, w, h, sstride, same_buf, draw2disp, hash_due))
        return 0;
    frame_raw = 1;
    return 1;
}

static uint32_t hash_raw_rows(void)
{
    uint32_t h = FNV_INIT;
    unsigned x, y;
    h = fnv_u32(h, raw_w);
    h = fnv_u32(h, raw_h);
    for (y = 0; y < (unsigned)raw_h; y++) {
        const uint8_t *row = raw_rows + y * raw_pitch;
        for (x = 0; x < (unsigned)raw_w; x++)
            h = fnv_u16(h, (row[2 * x] | row[2 * x + 1] << 8) & 0x7fff);
    }
    return h;
}

static uint32_t hash_frame(void)
{
    uint32_t h = FNV_INIT;
    unsigned x, y;
    if (last_is_raw && zhash_ok)
        return zhash;   /* the latest raw flip's hash, taken at flip time */
    if (last_is_raw && raw_rows) {
        h = fnv_u32(h, raw_w);
        h = fnv_u32(h, raw_h);
        for (y = 0; y < (unsigned)raw_h; y++) {
            const uint8_t *row = raw_rows + y * raw_pitch;
            for (x = 0; x < (unsigned)raw_w; x++)
                h = fnv_u16(h, (row[2 * x] | row[2 * x + 1] << 8) & 0x7fff);
        }
        return h;
    }
    if (!last_frame)
        return 0;
    h = fnv_u32(h, last_w);
    h = fnv_u32(h, last_h);
    for (y = 0; y < last_h; y++) {
        const uint8_t *row = (const uint8_t *)last_frame + y * last_pitch;
        if (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888) {
            const uint32_t *p = (const uint32_t *)row;
            for (x = 0; x < last_w; x++)
                h = fnv_u32(h, p[x] & 0xffffff);
        } else {
            const uint16_t *p = (const uint16_t *)row;
            uint16_t mask = pixfmt == RETRO_PIXEL_FORMAT_RGB565 ? 0xffff : 0x7fff;
            for (x = 0; x < last_w; x++)
                h = fnv_u16(h, p[x] & mask);
        }
    }
    return h;
}


static const char *get_opt(const char *key)
{
    int i;
    for (i = n_opts - 1; i >= 0; i--)
        if (!strcmp(opt_key[i], key))
            return opt_val[i];
    return NULL;
}

static void set_opt(const char *key, const char *val)
{
    if (n_opts >= MAX_OPTS)
        return;
    snprintf(opt_key[n_opts], sizeof(opt_key[0]), "%s", key);
    snprintf(opt_val[n_opts], sizeof(opt_val[0]), "%s", val);
    n_opts++;
}

static bool environment(unsigned cmd, void *data)
{
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = sys_dir;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *(const char **)data = save_dir;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        pixfmt = *(const enum retro_pixel_format *)data;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = core_log;
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool *)data = true;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool *)data = false;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *v = (struct retro_variable *)data;
        v->value = v->key ? get_opt(v->key) : NULL;
        return v->value != NULL;
    }
    case RETRO_ENVIRONMENT_SET_VARIABLES:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case RETRO_ENVIRONMENT_SET_MESSAGE:
    case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
        return true;
    default:
        return false;
    }
}

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
    if (!data)
        return;
    last_frame = data;
    last_w = w;
    last_h = h;
    last_pitch = pitch;
    vid_this_frame = 1;
    frames_with_video++;
}

static void audio_sample(int16_t l, int16_t r)
{
    audio_hash = fnv_u16(fnv_u16(audio_hash, (uint16_t)l), (uint16_t)r);
    audio_samples++;
    audio_nonzero += (l != 0) + (r != 0);
}

static size_t audio_batch(const int16_t *d, size_t frames)
{
    size_t i;
#ifdef __WIIU__
    if (audio_on)
        audio_ax_push(d, frames);
#endif
    for (i = 0; i < frames * 2; i++) {
        audio_hash = fnv_u16(audio_hash, (uint16_t)d[i]);
        audio_nonzero += d[i] != 0;
    }
    audio_samples += frames;
    return frames;
}

static void input_poll(void) {}

/* "mash": press START every 4 s and CROSS every second (offset), so intros and title menus move on;
 * from frame 1200 also hold UP/RIGHT in turns. Same script on every build, so runs repeat exactly. */
/* input=script:<name>: <name>.txt from the job files (bundled in the wuhb, else the bench dir), one line each:
 *   <frame> <hold> <button>[+<button>...]   press from <frame> for <hold> frames; buttons: up down left right
 *                                           cross circle square triangle start select l1 r1 l2 r2
 *   repeat <from> <period>                  presses at or after <from> repeat every <period> frames (gameplay)
 *   mash <frame> [<end>]                    from <frame> (until <end>), also the input=mash pattern
 * '#' starts a comment. Scripts get a game from boot into gameplay (checked with shots=1 on the x86 build). */
#define SCRIPT_MAX 256
static struct { int f, n; uint16_t mask; } script_ev[SCRIPT_MAX];
static int script_n, script_mash, script_mash_end, script_rep_from, script_rep_period;
static char script_name[40];

static int script_pressed(int f, unsigned id)
{
    int i;
    for (i = 0; i < script_n; i++) {
        int d = f - script_ev[i].f;
        if (d < 0 || !(script_ev[i].mask & (1u << id)))
            continue;
        if (script_rep_period > 0 && script_ev[i].f >= script_rep_from)
            d %= script_rep_period;
        if (d < script_ev[i].n)
            return 1;
    }
    return 0;
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
    int f = frame_no;
    (void)index;
    if (port != 0 || device != RETRO_DEVICE_JOYPAD || input_mode == 0 || id > 15)
        return 0;
    if (input_mode == 3) {
        if (script_pressed(f, id))
            return 1;
        if (script_mash < 0 || f < script_mash || (script_mash_end >= 0 && f >= script_mash_end))
            return 0;
    }
    if (id == RETRO_DEVICE_ID_JOYPAD_START)
        return f % 240 >= 120 && f % 240 < 126;
    if (id == RETRO_DEVICE_ID_JOYPAD_B)   /* cross */
        return f % 60 >= 30 && f % 60 < 36;
    if (input_mode == 2 && id == RETRO_DEVICE_ID_JOYPAD_A)   /* circle (confirm in US/EU FF7) */
        return f % 120 >= 60 && f % 120 < 66;
    if (f >= 1200 && id == RETRO_DEVICE_ID_JOYPAD_UP)
        return (f / 90) % 2 == 0;
    if (f >= 1200 && id == RETRO_DEVICE_ID_JOYPAD_RIGHT)
        return (f / 150) % 2 == 1;
    return 0;
}

#ifdef __WIIU__
/* the stock core (code buffer at 0x00802000) expects the frontend to provide this, as RetroArch does */
void wiiu_clear_cache(void *start, void *end)
{
    DCFlushRange(start, (uintptr_t)end - (uintptr_t)start);
    ICInvalidateRange(start, (uintptr_t)end - (uintptr_t)start);
}
#endif


/* ---- running one game ---- */

static void reset_memcards(void)
{
    char path[700];
    snprintf(path, sizeof(path), "%s/pcsx-card1.mcd", save_dir);
    remove(path);   /* every run starts with the same (new) memory card */
}


static void run_game(const char *label, const char *gpath, int frames)
{
    struct retro_game_info game;
    struct retro_system_av_info av;
    char path[700], line[1400], hashes[600] = "";
    uint64_t t0, t_load, t_run0, frame_t, worst = 0, sum_us = 0, steady_us = 0, worst_bp[BP_NUM];
    int worst_frame = 0;
    uint32_t worst_blocks = 0, worst_inval = 0;
    int ok, ci = 0, steady_n = 0, hl = 0;
    int hitch_n = 0;
    double fps_target;

    if (gpath[0] == '/' || strstr(gpath, ":/"))
        snprintf(path, sizeof(path), "%s", gpath);
    else
        snprintf(path, sizeof(path), "%s/%s", games_dir, gpath);

    snprintf(line, sizeof(line), "START %s", label);
    append_line("progress.txt", line);
    blog("START %s path=%s frames=%d input=%s%s", label, path, frames,
         input_mode == 3 ? "script:" : input_mode == 2 ? "mash2" : input_mode ? "mash" : "none", input_mode == 3 ? script_name : "");

    reset_memcards();
    last_frame = NULL;
    frame_no = frames_with_video = 0;
    audio_hash = FNV_INIT;
    audio_samples = audio_nonzero = 0;
    bp_reset();

    memset(&game, 0, sizeof(game));
    game.path = path;
    t0 = now_us();
    ok = retro_load_game(&game);
    t_load = now_us() - t0;
    if (!ok) {
        snprintf(line, sizeof(line), "RESULT %s status=LOADFAIL load_ms=%u", label, (unsigned)(t_load / 1000));
        blog("%s", line);
        append_line("results.txt", line);
        snprintf(line, sizeof(line), "END %s", label);
        append_line("progress.txt", line);
        return;
    }
    retro_get_system_av_info(&av);
    fps_target = av.timing.fps;
    blog("loaded %s in %u ms: %ux%u fps=%.3f rate=%.0f", label, (unsigned)(t_load / 1000), av.geometry.base_width,
         av.geometry.base_height, av.timing.fps, av.timing.sample_rate);
    if (split_req && gpulib_split)
        blog("split %s: %s", label, gpulib_split(1) ? "on (unai on two GPU threads)" : "not possible (renderer or settings)");

#ifdef __WIIU__
    if (sampler_on)
        samp_start();
#endif
    bp_reset();
    stats_window_reset();
#ifdef __WIIU__
    blog("diag %s crash=%d hb=%d bc=%d wdcore=%d cdcore=%d cdbuf=%d cdpreload=%d fstrace=%d fsraw=%d", label,
         crash_handler, hb_on, bc_mode, wd_core, &pcsxr_wiiu_cdr_core ? pcsxr_wiiu_cdr_core : -1,
         &pcsxr_wiiu_cd_bufsize ? pcsxr_wiiu_cd_bufsize : -1, &pcsxr_wiiu_cd_preload ? pcsxr_wiiu_cd_preload : -1,
         fs_trace, wiiu_fsraw_on);
    wd_start();
    hb_start();
    crash_install();
    bc_last = 0;
    wd_label = label;
    io_start(label, path);
#endif
    t_run0 = now_us();
    for (frame_no = 0; frame_no < frames;) {
        uint64_t f0 = now_us();
        uint64_t fb0[BP_NUM];
#if defined(PCSX_PROF) && PCSX_PROF >= 2
        uint32_t fc0_blocks = bp_cnt[BC_REC_BLOCKS], fc0_inval = bp_cnt[BC_REC_INVAL], fc0_cdr = bp_cnt[BC_CDR_SECTORS];
#endif
        uint64_t fcw0 = bp_cdwait_ticks();
#ifdef __WIIU__
        uint32_t faw0 = audio_ax_waited_ms;
#endif
        if (bp_enabled())
            bp_snapshot(fb0);
        frame_raw = vid_this_frame = 0;
        /* any flip in the 4 frames before a checkpoint: the checkpoint then has the latest flip's hash, as in
         * present=2 (a game at 30 fps or in a load flips less often than every frame) */
        hash_due = zhash_every || (ci < n_checkpoints && checkpoints[ci] - frame_no <= 4);
        if (&lightrec_frame_compiles)
            lightrec_frame_compiles = 0;
#ifdef __WIIU__
        if (stall_test == 1 && frame_no == 100)
            OSSleepTicks(OSMillisecondsToTicks(8000));	/* stalltest=1: the watchdog must report it */
        if (stall_test == 2 && frame_no == 100)
            stall_spin_core0();	/* stalltest=2: core 0 starved by a priority-1 spinner while the emu waits */
        if (crash_test && frame_no == 100)
            crash_test_now(crash_test);
        breadcrumb();
#endif
        bp_run_begin();
        retro_run();
        bp_run_end();
        if (idle_comp > 0 && lightrec_plugin_idle_compile)
            lightrec_plugin_idle_compile(idle_comp);   /* deterministic: N deferred compiles per frame */
        if (&lightrec_frame_compiles) {
            if (lightrec_frame_compiles > comp_max) {
                comp_max = lightrec_frame_compiles;
                comp_max_frame = frame_no + 1;
            }
            comp_frames_over += lightrec_frame_compiles > 20;
            {
                unsigned it = &lightrec_defer_stats ? lightrec_defer_stats[1] : 0;
                double ms = lightrec_frame_compiles * 0.21 + (it - interp_last) * 0.0012;
                interp_last = it;
                model_sum_ms += ms;
                model_over4 += ms > 4.0;
                if (ms > model_max_ms) {
                    model_max_ms = ms;
                    model_max_frame = frame_no + 1;
                }
            }
        }
        if (frame_raw)
            last_is_raw = 1;   /* stays raw for this game: a dupe can't be told from a 24-bit frame */
#ifdef __WIIU__
        if (present_on && present_thread_active()) {
            if (!frame_raw && vid_this_frame && pixfmt == RETRO_PIXEL_FORMAT_RGB565) {
                present_submit_rgb565(last_frame, last_w, last_h, last_pitch);
            }
        } else if (present_on)
            present_frame(last_frame, last_w, last_h, last_pitch, pixfmt == RETRO_PIXEL_FORMAT_RGB565);
#endif
        frame_no++;
        frame_t = now_us() - f0;
        sum_us += frame_t;
        if (hitch_ms > 0 && frame_no > 60 && bp_enabled()) {
            uint32_t aw = 0;
            double work_ms;
#ifdef __WIIU__
            aw = audio_ax_waited_ms - faw0;
#endif
            work_ms = frame_t / 1000.0 - aw;
            if (work_ms > hitch_ms) {
                hitch_n++;
                if (hitch_n <= HITCH_LINES) {
                    uint64_t fb1[BP_NUM];
                    char hl_[300];
                    int hn, k, b, used[BP_NUM] = { 0 };
                    double tpm = bp_ticks_per_us() * 1000;
                    bp_snapshot(fb1);
                    hn = snprintf(hl_, sizeof(hl_), "hitch %s f=%d ms=%.1f work=%.1f aw=%u cdwait=%.1f", label, frame_no,
                                  frame_t / 1000.0, work_ms, (unsigned)aw, (bp_cdwait_ticks() - fcw0) / tpm);
#if defined(PCSX_PROF) && PCSX_PROF >= 2
                    hn += snprintf(hl_ + hn, sizeof(hl_) - hn, " inval=%u blocks=%u cdr=%u", bp_cnt[BC_REC_INVAL] - fc0_inval,
                                   bp_cnt[BC_REC_BLOCKS] - fc0_blocks, bp_cnt[BC_CDR_SECTORS] - fc0_cdr);
#endif
                    for (k = 0; k < 4; k++) {
                        int best = -1;
                        for (b = 0; b < BP_NUM; b++)
                            if (!used[b] && (best < 0 || fb1[b] - fb0[b] > fb1[best] - fb0[best]))
                                best = b;
                        used[best] = 1;
                        hn += snprintf(hl_ + hn, sizeof(hl_) - hn, " %s=%.1f", bp_name(best), (fb1[best] - fb0[best]) / tpm);
                    }
                    blog("%s", hl_);
                }
            }
        }
        if (frame_no > 60) {   /* the first second includes BIOS/boot and first compiles */
            steady_us += frame_t;
            steady_n++;
            if (frame_t > worst) {
                worst = frame_t;
                worst_frame = frame_no;
                if (bp_enabled()) {
                    int b;
                    bp_snapshot(worst_bp);
                    for (b = 0; b < BP_NUM; b++)
                        worst_bp[b] -= fb0[b];
#if defined(PCSX_PROF) && PCSX_PROF >= 2
                    worst_blocks = bp_cnt[BC_REC_BLOCKS] - fc0_blocks;
                    worst_inval = bp_cnt[BC_REC_INVAL] - fc0_inval;
#endif
                }
            }
        }
        if (ci < n_checkpoints && frame_no == checkpoints[ci]) {
            if (snap_on)
                gpulib_sync();   /* the queued flips' hashes are taken on the GPU thread */
            hl += snprintf(hashes + hl, sizeof(hashes) - hl, " v%d=%08x a%d=%08x", frame_no, hash_frame(), frame_no,
                           audio_hash);
            ci++;
            if (shots_on) {
#ifdef __WIIU__
                zcap_flush(label);
#endif
                write_shot(label, frame_no);
#ifdef __WIIU__
                zcap_request(frame_no);
#endif
            }
        }
        if (now_us() - win_t0 >= (uint64_t)stats_secs * 1000000u)
            stats_window_emit(label, fps_target);
        if (pace_on && !audio_on && (!present_on || present_core >= 0) && fps_target > 0) {
            uint64_t due = t_run0 + (uint64_t)(frame_no * 1e6 / fps_target);
            uint64_t n = now_us();
#ifdef __WIIU__
            /* idlecomp=-1: deferred compiles in the wait, while 1 ms is left */
            while (idle_comp < 0 && lightrec_plugin_idle_compile && due > n + 1000 && lightrec_plugin_idle_compile(1))
                n = now_us();
            if (due > n)
                OSSleepTicks(OSMicrosecondsToTicks(due - n));
#else
            if (due > n)
                usleep(due - n);
#endif
        }
#ifdef __WIIU__
        if (frame_no % 30 == 0 && !WHBProcIsRunning())
            break;
        if (battery_mode && frame_no % 30 == 0 && present_core >= 0 && present_thread_active())
            present_set_status(battery_run, battery_n, frames ? frame_no * 1000 / frames : 0);
#endif
    }
#ifdef __WIIU__
    zcap_flush(label);
    io_stop(label);
    wd_label = NULL;
#endif
    {
        uint64_t run_us = now_us() - t_run0;
        double fps = run_us ? frame_no * 1e6 / run_us : 0;
        snprintf(line, sizeof(line),
                 "RESULT %s status=OK frames=%d load_ms=%u run_ms=%u fps=%.2f speed=%.1f avg_ms=%.3f steady_ms=%.3f "
                 "worst_ms=%.2f w=%u h=%u fmt=%d video_frames=%d audio_samples=%llu audio_nonzero=%llu%s",
                 label, frame_no, (unsigned)(t_load / 1000), (unsigned)(run_us / 1000), fps,
                 fps_target > 0 ? fps * 100 / fps_target : 0, frame_no ? sum_us / 1000.0 / frame_no : 0,
                 steady_n ? steady_us / 1000.0 / steady_n : 0, worst / 1000.0, last_w, last_h, (int)pixfmt,
                 frames_with_video, (unsigned long long)audio_samples, (unsigned long long)audio_nonzero, hashes);
        blog("%s", line);
        append_line("results.txt", line);
        if (chaos_n)
            blog("chaos %s n=%u hits=%u", label, chaos_n, chaos_hits);
    }
#ifdef __WIIU__
    if (present_on == 3)
        blog("zerocopy %s flips=%d fallbacks=%d single_copies=%u zcheck_draws=%u zcheck_changed=%u", label, zc_flips,
             zc_fallbacks, present_zc_single_copies, present_zcheck_draws, present_zcheck_changed);
    if (present_on >= 2 && present_gpu_copies + present_gpu_copy_fallbacks)
        blog("gpucopy %s copies=%u fallbacks=%u avg_ms=%.3f", label, present_gpu_copies, present_gpu_copy_fallbacks,
             present_gpu_copies ? OSTicksToMicroseconds(present_gpu_copy_ticks(1)) / 1000.0 / present_gpu_copies : 0);
#endif
    if (wiiu_codegen_sites) {
        char cs[300];
        if (wiiu_codegen_sites(cs, sizeof(cs)))
            blog("cgsites %s%s", label, cs);
    }
    if (bp_enabled() && worst_frame) {
        /* where the slowest frame (after the first second) went: the five biggest buckets */
        char wl[300];
        int wn, k, b, used[BP_NUM] = { 0 };
        wn = snprintf(wl, sizeof(wl), "worst %s frame=%d ms=%.1f blocks=%u inval=%u", label, worst_frame, worst / 1000.0,
                      (unsigned)worst_blocks, (unsigned)worst_inval);
        for (k = 0; k < 5; k++) {
            int best = -1;
            for (b = 0; b < BP_NUM; b++)
                if (!used[b] && (best < 0 || worst_bp[b] > worst_bp[best]))
                    best = b;
            if (best < 0 || !worst_bp[best])
                break;
            used[best] = 1;
            wn += snprintf(wl + wn, sizeof(wl) - wn, " %s=%.1f", bp_name(best), worst_bp[best] / bp_ticks_per_us() / 1000);
        }
        blog("%s", wl);
    }
    if (bp_enabled() && hitch_ms > 0)
        blog("hitches %s n=%d over_ms=%d", label, hitch_n, hitch_ms);
    if (bp_enabled()) {
        bp_gwait_line(label);
        bp_gthr_line(label);
        bp_cdwait_line(label);
        bp_totals_line(label);
        bp_gpu_hist_line(label);
    }
#ifdef __WIIU__
    if (sampler_on)
        samp_stop_and_dump(label);
#endif
    if (vramdump_on && gpulib_vram_synced) {
        /* 1 MiB, as stored (little-endian 15-bit pixels, 2048-byte lines): compared on the host to the
         * ps1-tests reference images */
        const uint16_t *v = gpulib_vram_synced();
        FILE *vf;
        snprintf(line, sizeof(line), "%s/shots/%s.vram", bench_dir, label);
        if (v && (vf = fopen(line, "wb"))) {
            fwrite(v, 2, 1024 * 512, vf);
            fclose(vf);
            blog("vramdump %s ok", label);
        } else
            blog("vramdump %s FAILED", label);
    }
    if (vramdump_on == 2) {
        /* vramdump=2: also the 2 MiB of PS1 RAM (as the core stores it), to disassemble hot JIT blocks offline */
        const void *ram = retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
        size_t sz = retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
        FILE *rf;
        snprintf(line, sizeof(line), "%s/shots/%s.ram", bench_dir, label);
        if (ram && sz && (rf = fopen(line, "wb"))) {
            fwrite(ram, 1, sz, rf);
            fclose(rf);
            blog("ramdump %s ok %u", label, (unsigned)sz);
        }
    }
    snprintf(line, sizeof(line), "UNLOADING %s", label);
    append_line("progress.txt", line);
    retro_unload_game();
    snprintf(line, sizeof(line), "END %s", label);
    append_line("progress.txt", line);
}

/* ---- config and list ---- */

/* job files (list.txt, config.txt): bundled in the wuhb (fs:/vol/content) first, else the bench dir on the card */
static FILE *open_job(const char *name, char *used, size_t used_size)
{
    FILE *f = NULL;
#ifdef __WIIU__
    snprintf(used, used_size, "fs:/vol/content/%s", name);
    f = fopen(used, "r");
#endif
    if (!f) {
        snprintf(used, used_size, "%s/%s", bench_dir, name);
        f = fopen(used, "r");
    }
    return f;
}

static int script_button(const char *b)
{
    static const char *names[16] = { "cross", "square", "select", "start", "up", "down", "left", "right",
                                     "circle", "triangle", "l1", "r1", "l2", "r2", "l3", "r3" };
    int i;
    for (i = 0; i < 16; i++)
        if (!strcmp(b, names[i]))
            return i;
    return -1;
}

/* 0 ok; on a bad line the run falls back to input=mash (logged) */
static int load_script(const char *name)
{
    char fn[60], used[700], line[160];
    int ln = 0;
    FILE *f;
    script_n = 0;
    script_mash = script_mash_end = script_rep_from = -1;
    script_rep_period = 0;
    snprintf(script_name, sizeof(script_name), "%s", name);
    snprintf(fn, sizeof(fn), "%s.txt", name);
    if (!(f = open_job(fn, used, sizeof(used)))) {
        blog("script %s: no %s", name, fn);
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        char *h = strchr(line, '#'), btn[100], *t;
        int a, b, nm, mask = 0;
        ln++;
        if (h)
            *h = 0;
        if (sscanf(line, " repeat %d %d", &a, &b) == 2) {
            script_rep_from = a, script_rep_period = b;
            continue;
        }
        if ((nm = sscanf(line, " mash %d %d", &a, &b)) >= 1) {
            script_mash = a;
            script_mash_end = nm == 2 ? b : -1;
            continue;
        }
        if (sscanf(line, " %d %d %99s", &a, &b, btn) != 3) {
            for (t = line; *t == ' ' || *t == '\t' || *t == '\r' || *t == '\n'; t++)
                ;
            if (!*t)
                continue;
            goto bad;
        }
        for (t = strtok(btn, "+"); t; t = strtok(NULL, "+")) {
            int k = script_button(t);
            if (k < 0)
                goto bad;
            mask |= 1 << k;
        }
        if (script_n == SCRIPT_MAX)
            goto bad;
        script_ev[script_n].f = a, script_ev[script_n].n = b, script_ev[script_n].mask = (uint16_t)mask;
        script_n++;
    }
    fclose(f);
    blog("script %s: %d presses from %s%s", name, script_n, used, script_rep_period > 0 ? " (repeating)" : "");
    return 0;
bad:
    fclose(f);
    blog("script %s: bad line %d in %s, using input=mash", name, ln, used);
    return -1;
}

static void read_config(void)
{
    char path[700], buf[256];
    FILE *f;
    f = open_job("config.txt", path, sizeof(path));
    if (!f)
        return;
    while (fgets(buf, sizeof(buf), f)) {
        char *eq;
        strip(buf);
        if (!buf[0] || buf[0] == '#' || !(eq = strchr(buf, '=')))
            continue;
        *eq++ = 0;
        if (!strcmp(buf, "frames"))
            default_frames = atoi(eq);
        else if (!strcmp(buf, "checkpoints")) {
            char *p = eq;
            n_checkpoints = 0;
            while (*p && n_checkpoints < MAX_CHECKPOINTS) {
                checkpoints[n_checkpoints++] = atoi(p);
                p = strchr(p, ',');
                if (!p)
                    break;
                p++;
            }
        } else if (!strcmp(buf, "pace"))
            pace_on = atoi(eq);
        else if (!strcmp(buf, "sampler"))
            sampler_on = atoi(eq);
        else if (!strcmp(buf, "sampler_hz"))
            sampler_hz = atoi(eq) > 0 ? atoi(eq) : 1000;
        else if (!strcmp(buf, "present"))
            present_on = atoi(eq);
        else if (!strcmp(buf, "zhash_every"))
            zhash_every = atoi(eq);
        else if (!strcmp(buf, "present_core"))
            present_core = atoi(eq);
#ifdef __WIIU__
        else if (!strcmp(buf, "raw_fmt"))
            present_raw_fmt = strtoul(eq, NULL, 0);
        else if (!strcmp(buf, "raw_comp"))
            present_raw_comp = strtoul(eq, NULL, 0);
#endif
        else if (!strcmp(buf, "shots"))
            shots_on = atoi(eq);
        else if (!strcmp(buf, "autoexit"))
            auto_exit = atoi(eq);
        else if (!strcmp(buf, "audio"))
            audio_on = atoi(eq);
        else if (!strcmp(buf, "battery"))
            battery_mode = atoi(eq);
        else if (!strcmp(buf, "prof"))
            prof_default = atoi(eq);
        else if (!strcmp(buf, "stats_secs"))
            stats_secs = atoi(eq) > 0 ? atoi(eq) : 5;
        else if (!strcmp(buf, "hitch_ms"))
            hitch_ms = atoi(eq);
        else if (!strncmp(buf, "opt.", 4))
            set_opt(buf + 4, eq);
        else if (!strncmp(buf, "prof.", 5))
            bp_config(buf + 5, atoi(eq));
    }
    fclose(f);
}


#ifdef __WIIU__
/* The core calls exit(1) when it can't initialise (e.g. the custom memory map fails). A wut app that just exits
 * never gets back to the menu, so finish through ProcUI here instead. */
static volatile int clean_exit;
static void exit_handler(void)
{
    if (clean_exit)
        return;
    clean_exit = 1;
    spin_stop = 1;
    blog("EXIT: the core called exit() (init failure?), returning to the menu");
    blog("CEMU_RUN_DONE");
    OSSleepTicks(OSMillisecondsToTicks(1500));
    SYSLaunchMenu();
    while (WHBProcIsRunning())
        OSSleepTicks(OSMillisecondsToTicks(100));
    WHBLogUdpDeinit();
    WHBProcShutdown();
}
#endif

#ifndef __WIIU__
/* list keys only the Wii U build reads: not reported as unknown by the host build */
static int wiiu_only_key(const char *k)
{
    static const char *const keys[] = { "crashtest", "crash", "hb", "bc", "iostress", "iosize", "iogap", "iosolo",
                                        "cdbuf", "cdpreload", "fsraw", "fstrace", "ioprio", "wdcore", "cdcore", NULL };
    int n;
    for (n = 0; keys[n]; n++)
        if (!strcmp(k, keys[n]))
            return 1;
    return 0;
}
#endif

int main(int argc, char **argv)
{
    char path[700], buf[512];
    static char labels[MAX_GAMES][64], paths[MAX_GAMES][400];
    static int frames_for[MAX_GAMES], input_for[MAX_GAMES];
    static char extra_for[MAX_GAMES][200];
    static char script_for[MAX_GAMES][40];
    int n_games = 0, i;
    FILE *f;

#ifdef __WIIU__
    WHBProcInit();
    WHBLogCafeInit();
    OSInitMutex(&blog_sd_lock);
    /* no address after the wait (bench_net_wait): log to the card */
    net_wait_ms = bench_net_wait(&net_ip);
    WHBLogUdpInit();
    if (!net_ip)
        blog_to_sd = 1;
    atexit(exit_handler);
    (void)argc;
    (void)argv;
#else
    if (argc > 1)
        snprintf(bench_dir, sizeof(bench_dir), "%s", argv[1]);
#endif
    start_us = now_us();
    snprintf(games_dir, sizeof(games_dir), "%s/games", bench_dir);
#ifdef BENCH_APP
    /* several bench apps share the games; each keeps its config and results in its own dir */
    mkdir(bench_dir, 0777);
    snprintf(bench_dir + strlen(bench_dir), sizeof(bench_dir) - strlen(bench_dir), "/%s", BENCH_APP);
    mkdir(bench_dir, 0777);
#endif
    snprintf(sys_dir, sizeof(sys_dir), "%s/system", bench_dir);
    snprintf(save_dir, sizeof(save_dir), "%s/saves", bench_dir);
    mkdir(sys_dir, 0777);
    mkdir(save_dir, 0777);
    snprintf(path, sizeof(path), "%s/shots", bench_dir);
    mkdir(path, 0777);

    /* bench defaults, overridable from config.txt (later entries win) */
    set_opt("pcsx_rearmed_bios", "HLE");
    set_opt("pcsx_rearmed_show_bios_bootlogo", "disabled");
    set_opt("pcsx_rearmed_memcard2", "disabled");
    set_opt("pcsx_rearmed_frameskip_type", "disabled");
    /* RetroArch passes every option's default; the core leaves an unanswered option at 0, which turned
     * the GPU thread and CD read-ahead off in spike 2. These two are the core's own defaults. */
    set_opt("pcsx_rearmed_gpu_thread_rendering", "auto");
    set_opt("pcsx_rearmed_cd_readahead", "12");
    read_config();

    blog("pcsx_bench start: build=%s frames=%d present=%d pace=%d sampler=%d/%dHz prof=%s dir=%s", BENCH_BUILD, default_frames,
         present_on, pace_on, sampler_on, sampler_hz, bp_level_name(), bench_dir);
#ifdef __WIIU__
    blog("net: %s after %d ms (ip %u.%u.%u.%u)%s", net_ip ? "address" : "NO address", net_wait_ms, (unsigned)(net_ip >> 24),
         (unsigned)(net_ip >> 16 & 255), (unsigned)(net_ip >> 8 & 255), (unsigned)(net_ip & 255),
         blog_to_sd ? ": logging to log.txt on the card" : "");
#endif
    log_system();
    for (i = 0; i < n_opts; i++)
        blog("opt %s=%s", opt_key[i], opt_val[i]);

    f = open_job("list.txt", path, sizeof(path));
    if (f)
        blog("job: %s", path);
    if (!f) {
        blog("no list file %s", path);
        goto out;
    }
    while (n_games < MAX_GAMES && fgets(buf, sizeof(buf), f)) {
        char *p1, *p2;
        strip(buf);
        if (!buf[0] || buf[0] == '#' || !(p1 = strchr(buf, '|')))
            continue;
        *p1++ = 0;
        frames_for[n_games] = default_frames;
        input_for[n_games] = 1;
        extra_for[n_games][0] = 0;
        if ((p2 = strchr(p1, '|'))) {
            char *kv = p2 + 1, *tok;
            *p2 = 0;
            snprintf(extra_for[n_games], sizeof(extra_for[0]), "%s", kv);
            for (tok = strtok(kv, ","); tok; tok = strtok(NULL, ",")) {
                if (!strncmp(tok, "frames=", 7))
                    frames_for[n_games] = atoi(tok + 7);
                else if (!strcmp(tok, "input=none"))
                    input_for[n_games] = 0;
                else if (!strcmp(tok, "input=mash"))
                    input_for[n_games] = 1;
                else if (!strcmp(tok, "input=mash2"))
                    input_for[n_games] = 2;
                else if (!strncmp(tok, "input=script:", 13)) {
                    input_for[n_games] = 3;
                    snprintf(script_for[n_games], sizeof(script_for[0]), "%s", tok + 13);
                }
            }
        }
        snprintf(labels[n_games], sizeof(labels[0]), "%s", buf);
        snprintf(paths[n_games], sizeof(paths[0]), "%s", p1);
        n_games++;
    }
    fclose(f);
    blog("%d games in list", n_games);

    retro_set_environment(environment);
    retro_set_video_refresh(video_refresh);
    retro_set_audio_sample(audio_sample);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(input_poll);
    retro_set_input_state(input_state);
    retro_init();
    {
        struct retro_system_info si;
        retro_get_system_info(&si);
        blog("core: %s %s", si.library_name, si.library_version);
    }
#ifdef __WIIU__
    spinners_start();
    {
        int want = present_on || (battery_mode && present_core >= 0), k;	/* battery: GamePad status */
        for (k = 0; k < n_games; k++)
            if (strstr(extra_for[k], "present=") && !strstr(extra_for[k], "present=0"))
                want = 1;
        if (want) {
            if (present_core >= 0) {
                present_ready = present_thread_start(present_core);
                blog("present: GX2 thread on core %d %s (raw_fmt=0x%x raw_comp=0x%08x)", present_core,
                     present_ready ? "up" : "FAILED", (unsigned)present_raw_fmt, (unsigned)present_raw_comp);
                blog("present: GPU copy self-test %s", present_gpu_copy_selftest < 0 ? "not run" :
                     present_gpu_copy_selftest ? "ok (GPU copy at flip on)" : "FAILED (CPU copy at flip)");
            } else
                present_ready = present_init();
            if (!present_ready)
                blog("present: GX2 init failed, running headless");
        }
        if (!present_ready)
            present_on = 0;
        want = audio_on;
        for (k = 0; k < n_games; k++)
            if (strstr(extra_for[k], "audio=1"))
                want = 1;
        if (want) {
            audio_ready = audio_ax_init();
            blog("audio: AX %s (two voices, 8192-sample rings, 44.1 -> 48 kHz)", audio_ready ? "up" : "FAILED");
        }
        if (!audio_ready)
            audio_on = 0;
    }
#endif
    {
        int first = 0, last = n_games;	/* entries this launch runs: [first, last) */
        if (battery_mode && n_games > 0) {
            /* the state file holds the next entry; it's advanced BEFORE the run, so a run that crashes or hangs
             * is skipped on the next launch. A START without an END in progress.txt is reported as a CRASH. */
            char st[700], lastline[200] = "", l2[200];
            FILE *sf;
            int next = 0;
            snprintf(st, sizeof(st), "%s/battery-next.txt", bench_dir);
            if ((sf = fopen(st, "r"))) {
                if (fscanf(sf, "%d", &next) != 1)
                    next = 0;
                fclose(sf);
            }
            snprintf(st, sizeof(st), "%s/progress.txt", bench_dir);
            if ((sf = fopen(st, "r"))) {
                while (fgets(l2, sizeof(l2), sf))
                    if (l2[0] != '\n')
                        snprintf(lastline, sizeof(lastline), "%s", l2);
                fclose(sf);
                strip(lastline);
                if (!strncmp(lastline, "START ", 6)) {
                    char crash[300];
                    snprintf(crash, sizeof(crash), "RESULT %s status=CRASH (no END: crashed or hung, skipped)", lastline + 6);
                    blog("%s", crash);
                    append_line("results.txt", crash);
                    snprintf(crash, sizeof(crash), "END %s CRASH", lastline + 6);
                    append_line("progress.txt", crash);
                }
            }
            if (next < 0 || next >= n_games)
                next = 0;	/* wrap: a finished battery starts over */
            first = next;
            last = next + 1;
            snprintf(st, sizeof(st), "%s/battery-next.txt", bench_dir);
            if ((sf = fopen(st, "w"))) {
                fprintf(sf, "%d\n", last);
                fclose(sf);
            }
            snprintf(st, sizeof(st), "%s/battery-norelaunch", bench_dir);
            battery_relaunch = last < n_games;
            if (battery_relaunch && (sf = fopen(st, "r"))) {
                fclose(sf);
                battery_relaunch = 0;	/* the Cemu harness launches each run itself */
                blog("[battery] battery-norelaunch: back to the menu after this run");
            }
            blog("[battery] run %d/%d: %s", first + 1, n_games, labels[first]);
            battery_run = first;
            battery_n = n_games;
        }
    for (i = first; i < last; i++) {
#ifdef __WIIU__
        if (!WHBProcIsRunning())
            break;
#endif
        input_mode = input_for[i];
        if (input_mode == 3 && load_script(script_for[i]))
            input_mode = 1;
        {
            /* per-game overrides from list.txt: present=, sampler=, pace=, opt.<key>=<value> */
            int save_present = present_on, save_sampler = sampler_on, save_pace = pace_on, save_opts = n_opts, save_audio = audio_on, save_shots = shots_on;
            int run_prof = prof_default, run_unai = 0, run_flip = 0, run_zcs = 1, run_zcheck = 0;
            int run_snap = 0, run_hostraw = 0;
            int run_gpucopy = 1, run_xferbatch = 0;
            int run_split = 0;
            int run_pcdump = 0;
            int run_psxout = 0;
            int run_defer = 0, run_hot = 128, run_idlecomp = 0;
            int run_chaos = 0;
            char kv[200], *tok;
            snprintf(kv, sizeof(kv), "%s", extra_for[i]);
            stall_test = 0;
#ifdef __WIIU__
            crash_test = 0;
            crash_handler = 1;
            hb_on = 1;
            bc_mode = 1;
            wd_core = 2;
            io_core = -1;
            io_size = 2352;
            io_gap_us = io_solo = 0;
            io_prio = -1;
            fs_trace = 0;
            wiiu_fsraw_on = 0;	/* bench: off unless the run says fsraw=1 */
            if (&pcsxr_wiiu_cd_bufsize)
                pcsxr_wiiu_cd_bufsize = 128 * 1024;
            if (&pcsxr_wiiu_cd_preload)
                pcsxr_wiiu_cd_preload = 0;
            if (&pcsxr_wiiu_cdr_core)
                pcsxr_wiiu_cdr_core = 0;
#endif
            for (tok = strtok(kv, ","); tok; tok = strtok(NULL, ",")) {
                char *eq = strchr(tok, '=');
                if (!eq) {
                    blog("list key %s ignored (unknown) for %s", tok, labels[i]);
                    continue;
                }
                *eq++ = 0;
                if (!strcmp(tok, "present"))
                    present_on = present_ready ? atoi(eq) : 0;
                else if (!strcmp(tok, "sampler"))
                    sampler_on = atoi(eq);
                else if (!strcmp(tok, "pace"))
                    pace_on = atoi(eq);
                else if (!strcmp(tok, "prof"))
                    run_prof = atoi(eq);
                else if (!strcmp(tok, "audio"))
                    audio_on = audio_ready ? atoi(eq) : 0;
                else if (!strcmp(tok, "gpu"))
                    run_unai = !strcmp(eq, "unai");
                else if (!strcmp(tok, "flip")) {
                    run_flip = atoi(eq);
                    if (run_flip != 0 && run_flip != 3) {
                        blog("flip=%d unsupported (0 or 3), using 0", run_flip);
                        run_flip = 0;
                    }
                }
                else if (!strcmp(tok, "zcs"))
                    run_zcs = atoi(eq);
                else if (!strcmp(tok, "shots"))
                    shots_on = atoi(eq);	/* per run: screenshots write to the card (through Aroma) */
                else if (!strcmp(tok, "zcheck"))
                    run_zcheck = atoi(eq);
                else if (!strcmp(tok, "defer"))
                    run_defer = atoi(eq);
                else if (!strcmp(tok, "hot"))
                    run_hot = atoi(eq);
                else if (!strcmp(tok, "idlecomp"))
                    run_idlecomp = atoi(eq);
                else if (!strcmp(tok, "gpucopy"))
                    run_gpucopy = atoi(eq);
                else if (!strcmp(tok, "xferbatch"))
                    run_xferbatch = atoi(eq);
                else if (!strcmp(tok, "chaos"))
                    run_chaos = atoi(eq);
                else if (!strcmp(tok, "stalltest"))
                    stall_test = atoi(eq);
#ifdef __WIIU__
                else if (!strcmp(tok, "crashtest"))
                    crash_test = atoi(eq);
                else if (!strcmp(tok, "crash"))
                    crash_handler = atoi(eq);
                else if (!strcmp(tok, "hb"))
                    hb_on = atoi(eq);
                else if (!strcmp(tok, "bc"))
                    bc_mode = atoi(eq);
                else if (!strcmp(tok, "iostress"))
                    io_core = atoi(eq);
                else if (!strcmp(tok, "iosize"))
                    io_size = atoi(eq);
                else if (!strcmp(tok, "iogap"))
                    io_gap_us = atoi(eq);
                else if (!strcmp(tok, "iosolo"))
                    io_solo = atoi(eq);
                else if (!strcmp(tok, "cdbuf") && &pcsxr_wiiu_cd_bufsize)
                    pcsxr_wiiu_cd_bufsize = atoi(eq);
                else if (!strcmp(tok, "cdpreload") && &pcsxr_wiiu_cd_preload)
                    pcsxr_wiiu_cd_preload = atoi(eq);
                else if (!strcmp(tok, "fsraw"))
                    wiiu_fsraw_on = atoi(eq);
                else if (!strcmp(tok, "fstrace"))
                    fs_trace = atoi(eq);
                else if (!strcmp(tok, "ioprio"))
                    io_prio = atoi(eq);
                else if (!strcmp(tok, "wdcore"))
                    wd_core = atoi(eq);
                else if (!strcmp(tok, "cdcore")) {
                    if (&pcsxr_wiiu_cdr_core)
                        pcsxr_wiiu_cdr_core = atoi(eq);
                    else
                        blog("cdcore ignored: no Wii U CD-ROM thread in this build");
                }
#endif
                else if (!strcmp(tok, "pcdump"))
                    run_pcdump = atoi(eq);
                else if (!strcmp(tok, "psxout"))
                    run_psxout = atoi(eq);
                else if (!strcmp(tok, "split"))
                    run_split = atoi(eq);
                else if (!strcmp(tok, "snap"))
                    run_snap = atoi(eq);
                else if (!strcmp(tok, "hostraw"))
                    run_hostraw = atoi(eq);
                else if (!strcmp(tok, "vramdump"))
                    vramdump_on = atoi(eq);
                else if (!strncmp(tok, "opt.", 4)) {
                    set_opt(tok + 4, eq);
                    blog("opt %s=%s (for %s)", tok + 4, eq, labels[i]);
                }
                else if (!strcmp(tok, "frames") || !strcmp(tok, "input"))
                    ;	/* read with the list */
#ifndef __WIIU__
                else if (wiiu_only_key(tok))
                    ;
#endif
                else
                    blog("list key %s ignored (unknown) for %s", tok, labels[i]);
            }
#ifdef __WIIU__
            pl_vout_raw_cb = present_on >= 2 && present_thread_active() ? bench_raw_vout : NULL;
            present_zc_single = run_zcs;
            present_zc_single_copies = 0;
            present_zcheck = run_zcheck;
            present_zcheck_draws = present_zcheck_changed = 0;
            present_gpu_copy = run_gpucopy && present_gpu_copy_selftest != 0;
            present_gpu_copies = present_gpu_copy_fallbacks = 0;
            present_gpu_copy_ticks(1);
            (void)run_hostraw;
#else
            (void)run_zcs;
            (void)run_zcheck;
            (void)run_gpucopy;
            pl_vout_raw_cb = run_hostraw || run_snap ? bench_raw_vout : NULL;
#endif
            if (&gpulib_xfer_batch) {	/* piecewise CPU-to-VRAM transfers gathered into one upload (gpu.c) */
                gpulib_xfer_batch = run_xferbatch;
                gpulib_xfer_batched = 0;
            }
            /* snapshot flips only when the frontend takes every flip itself (else gpulib would read VRAM unsynced) */
            snap_on = run_snap && pl_vout_raw_cb && &gpulib_snap_mode && &gpu_async_snap_cb && gpulib_queue_snap;
            if (&gpulib_snap_mode)
                gpulib_snap_mode = snap_on;
            if (&gpu_async_snap_cb)
                gpu_async_snap_cb = snap_exec;
            if (run_snap && !snap_on)
                blog("snap=%d ignored: no raw flip callback or no snapshot support in this build", run_snap);
            snap_queued = snap_drops = snap_syncs = 0;
            if (&lightrec_defer_max) {
                lightrec_defer_max = run_defer;
                lightrec_defer_hot = run_hot;
            } else if (run_defer)
                blog("defer=%d ignored: this build has no deferred compiles", run_defer);
            idle_comp = run_idlecomp;
            chaos_n = run_chaos > 0 ? (unsigned)run_chaos : 0;
            chaos_hits = 0;
            if (&gpu_async_chaos_fn)
                gpu_async_chaos_fn = chaos_n ? chaos_point : NULL;
            else if (chaos_n)
                blog("chaos=%d ignored: no async GPU in this build", run_chaos);
            split_req = run_split;
            pcdump_on = run_pcdump;
            psxout_on = run_psxout;
            tty_len = 0;
            if (pcsx_set_psxout)
                pcsx_set_psxout(run_psxout);
#ifdef __WIIU__
            audio_ax_idle = idle_comp < 0 && lightrec_plugin_idle_compile ? bench_idle_compile : NULL;
#endif
            if (&gpu_async_flip_mode)
                gpu_async_flip_mode = run_flip;
            if (&gpu_dual_unai)
                gpu_dual_unai = run_unai;
            else if (run_unai)
                blog("gpu=unai ignored: this build has one renderer");
            bp_enable(run_prof);
#ifdef __WIIU__
            audio_ax_pace = pace_on;
#endif
            if (!run_prof)
                sampler_on = 0;
            blog("run %s: gpu=%s prof=%d present=%d pace=%d%s sampler=%d audio=%d flip=%d", labels[i],
                 &gpu_dual_unai ? (run_unai ? "unai" : "peops") : "builtin", bp_enabled(), present_on, pace_on,
                 pace_on && audio_on ? "(audio clock)" : "", sampler_on, audio_on, run_flip);
            last_is_raw = 0;
            zhash_ok = zc_flips = zc_fallbacks = shot_ok = 0;
            raw_rows = NULL;
            run_game(labels[i], paths[i], frames_for[i]);
            if (snap_on) {
                gpulib_sync();
                blog("snaptotal %s queued=%u taken=%u drops=%u syncs=%u", labels[i], snap_q_total,
                     &gpu_async_snaps ? gpu_async_snaps : 0, snap_drop_total, snap_sync_total);
            }
            if (&lightrec_frame_compiles)
                blog("compiles %s max=%u at_frame=%u frames_over20=%u", labels[i], comp_max, comp_max_frame,
                     comp_frames_over);
            if (&lightrec_frame_compiles)
                blog("jitmodel %s worst_ms=%.1f at_frame=%u frames_over4ms=%u total_ms=%.0f", labels[i], model_max_ms,
                     model_max_frame, model_over4, model_sum_ms);
            model_max_ms = model_sum_ms = 0;
            model_max_frame = model_over4 = interp_last = 0;
            comp_max = comp_max_frame = comp_frames_over = 0;
            if (&lightrec_defer_stats && lightrec_defer_max) {
                blog("defertotal %s deferred=%u interp=%u hot=%u idle=%u", labels[i], lightrec_defer_stats[0],
                     lightrec_defer_stats[1], lightrec_defer_stats[2], lightrec_defer_stats[3]);
                memset(lightrec_defer_stats, 0, sizeof(lightrec_defer_stats));
            }
            snap_q_total = snap_drop_total = snap_sync_total = 0;
            if (split_req && &gpu_async_split_stats)
                blog("splittotal %s hazards=%u barriers=%u a_waits=%u b_waits=%u", labels[i], gpu_async_split_stats[0],
                     gpu_async_split_stats[1], gpu_async_split_stats[2], gpu_async_split_stats[3]);
            if (&gpu_async_snaps)
                gpu_async_snaps = 0;
            if (&gpulib_xfer_batch && gpulib_xfer_batch) {
                blog("xferbatch %s batched=%u", labels[i], gpulib_xfer_batched);
                gpulib_xfer_batch = 0;
            }
            pl_vout_raw_cb = NULL;
            if (&gpulib_snap_mode)
                gpulib_snap_mode = 0;
            snap_on = 0;
            present_on = save_present;
            sampler_on = save_sampler;
            pace_on = save_pace;
            n_opts = save_opts;
            vramdump_on = 0;
#ifdef __WIIU__
            if (audio_ready)
                audio_ax_reset();
#endif
            audio_on = save_audio;
            shots_on = save_shots;
        }
    }
    blog("BENCH_DONE ran=%d", i - first);
    if (battery_mode && !battery_relaunch && last >= n_games)
        blog("[battery] BATTERY_DONE runs=%d", n_games);
    }
    retro_deinit();

out:
#ifdef __WIIU__
    clean_exit = 1;
    spin_stop = 1;
    blog("CEMU_RUN_DONE");
    if (auto_exit) {
        int k;
        for (k = 0; k < 20 && WHBProcIsRunning(); k++)
            OSSleepTicks(OSMillisecondsToTicks(100));
        if (battery_relaunch) {
            blog("[battery] relaunching for the next run");
            SYSRelaunchTitle(0, NULL);
        } else
            SYSLaunchMenu();
    }
    while (WHBProcIsRunning())
        OSSleepTicks(OSMillisecondsToTicks(100));
    /* GX2 goes down only after ProcUI has released the foreground, as in the wut samples: shutting it down
     * first left the console on a frozen picture instead of returning to the menu (spike 1) */
    if (present_ready && present_core >= 0)
        present_thread_exit();
    else if (present_ready)
        present_shutdown();
    if (audio_ready)
        audio_ax_shutdown();
    WHBLogUdpDeinit();
    WHBLogCafeDeinit();
    WHBProcShutdown();
#endif
    return 0;
}
