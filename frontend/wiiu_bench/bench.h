/* pcsx_bench internals shared by bench.c, bench_stats.c, bench_diag.c and bench_io.c (not a public API) */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "libretro.h"
#include "pcsx_prof.h"

#ifdef __WIIU__
#include <coreinit/alarm.h>
#include <coreinit/cache.h>
#include <coreinit/context.h>
#include <coreinit/core.h>
#include <coreinit/dynload.h>
#include <coreinit/exception.h>
#include <coreinit/memorymap.h>
#include <coreinit/fastmutex.h>
#include <coreinit/mutex.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memheap.h>
#include <coreinit/systeminfo.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <whb/log.h>
#include <whb/log_cafe.h>
#include <whb/log_udp.h>
#include <whb/proc.h>
#include <nn/ac.h>
#include <sysapp/launch.h>
#include "present_gx2.h"
#include "audio_ax.h"
#define BENCH_DIR_DEFAULT "fs:/vol/external01/wiiu/pcsx_bench"
#else
#define BENCH_DIR_DEFAULT "bench"
#endif

#define MAX_GAMES 256
#define MAX_CHECKPOINTS 16
#define MAX_OPTS 64

/* ---- core symbols, weak: a build without the feature leaves them NULL ---- */
extern int gpu_dual_unai __attribute__((weak));	/* BUILTIN_GPU=dual: renderer for the next loaded game */
extern int gpu_async_flip_mode __attribute__((weak));	/* gpu_async.c: 0 wait, 3 delayed+catch-up */
extern const uint16_t *gpulib_vram_synced(void) __attribute__((weak));
extern unsigned int gpulib_flip_stats[7] __attribute__((weak));
extern unsigned int gpu_async_stats[5] __attribute__((weak));
extern void (*gpu_async_chaos_fn)(int point) __attribute__((weak));
/* deferred compiles (lightrec.c): defer=N compiles per frame, then interpret; idlecomp=N per frame at its end, -1 timed in the pacing wait */
extern int lightrec_defer_max __attribute__((weak)), lightrec_defer_hot __attribute__((weak));
extern unsigned int lightrec_frame_compiles __attribute__((weak)), lightrec_defer_stats[4] __attribute__((weak));
extern int lightrec_plugin_idle_compile(int max) __attribute__((weak));
extern void pcsx_dbg_regs(uint32_t *out) __attribute__((weak));
extern void pcsx_set_psxout(int on) __attribute__((weak));
extern uint32_t pcsx_pc_ring[256] __attribute__((weak));
extern unsigned int pcsx_pc_n __attribute__((weak));
/* split=1: unai over two GPU threads (gpu_async.c split rendering) */
extern int gpulib_split(int on) __attribute__((weak));
extern unsigned int gpu_async_split_stats[4] __attribute__((weak));
/* snapshot flips (gpu.c/gpu_async.c): snap=1 queues each flip into the GPU thread's command stream */
extern int gpulib_snap_mode __attribute__((weak)), gpulib_snap_flip __attribute__((weak));
extern int gpulib_queue_snap(int ofs, int w, int h, int sstride, int flags) __attribute__((weak));
extern void gpulib_sync(void) __attribute__((weak));
extern void (*gpu_async_snap_cb)(const void *vram, int ofs, int w, int h, int sstride, int flags) __attribute__((weak));
extern unsigned int gpu_async_snaps __attribute__((weak));
/* piecewise CPU-to-VRAM transfers gathered into one queued upload (gpu.c) */
extern int gpulib_xfer_batch __attribute__((weak));
extern unsigned int gpulib_xfer_batched __attribute__((weak));
extern int gpulib_flip_same_buffer(void) __attribute__((weak));
extern int gpulib_draw_to_display(void) __attribute__((weak));
extern unsigned wiiu_codegen_switches(void) __attribute__((weak));	/* codegen_wiiu.c: RW/RX switches */
extern uint64_t wiiu_codegen_switch_ticks(void) __attribute__((weak));
extern int wiiu_codegen_sites(char *out, int size) __attribute__((weak));
extern int pcsxr_wiiu_cdr_core __attribute__((weak));	/* cdcore=N: CD-ROM read-ahead thread's core */
extern int pcsxr_wiiu_cd_bufsize __attribute__((weak));	/* cdbuf=N: disc image stdio buffer (default 128 KB) */
extern int pcsxr_wiiu_cd_preload __attribute__((weak));	/* cdpreload=1: whole image in RAM, no FS calls in play */
extern int (*pl_vout_raw_cb)(const void *vram, int vram_ofs, int w, int h, int sstride);

void blog(const char *fmt, ...);

/* ---- hashing over values ---- */
#define FNV_INIT 0x811c9dc5u
static inline uint32_t fnv_u8(uint32_t h, uint8_t b) { return (h ^ b) * 0x01000193u; }
static inline uint32_t fnv_u16(uint32_t h, uint16_t v) { return fnv_u8(fnv_u8(h, v & 0xff), v >> 8); }
static inline uint32_t fnv_u32(uint32_t h, uint32_t v) { return fnv_u16(fnv_u16(h, v & 0xffff), v >> 16); }

/* bench-internal names: hidden visibility, never exported next to the core's symbols */
#pragma GCC visibility push(hidden)

/* bench.c: settings and per-game state */
extern char bench_dir[512];
extern int present_on, pace_on, sampler_on, sampler_hz, audio_on;
extern int frame_no;
extern enum retro_pixel_format pixfmt;
extern const void *last_frame;
extern unsigned last_w, last_h;
extern size_t last_pitch;
extern int last_is_raw;
extern uint16_t *shot_buf;
extern int shot_w, shot_h, shot_ok;
extern int snap_on;
extern volatile unsigned snap_queued, snap_drops, snap_syncs;
extern int split_req, pcdump_on;
uint64_t now_us(void);
void append_line(const char *file, const char *line);

/* bench_stats.c: per-core load, PC sampler, stats lines */
void stats_window_reset(void);
void stats_window_emit(const char *label, double fps_target);
extern uint64_t win_t0;
#ifdef __WIIU__
extern volatile int spin_stop;
void spinners_start(void);
void samp_start(void);
void samp_stop_and_dump(const char *label);
#endif

/* bench_diag.c: chaos points, TTY capture, watchdog, crash handler, heartbeats, breadcrumbs, network wait */
extern unsigned chaos_n;
extern volatile unsigned chaos_hits;
void chaos_point(int point);
extern int psxout_on, tty_len;
void core_log(enum retro_log_level level, const char *fmt, ...);
void log_system(void);
#ifdef __WIIU__
extern volatile const char *wd_label;
extern int wd_core, crash_test, crash_handler, hb_on, bc_mode;
extern uint64_t bc_last;
void wd_start(void);
void stall_spin_core0(void);
void crash_install(void);
void crash_test_now(int n);
void hb_start(void);
void breadcrumb(void);
int bench_net_wait(uint32_t *ip);
#endif

/* bench_io.c: screenshots, GPU-time capture, I/O stress, file system trace */
void write_shot(const char *label, int frame);
#ifdef __WIIU__
extern int io_core, io_size, io_gap_us, io_solo, io_prio;
extern volatile uint32_t io_reads, io_errs;
extern int fs_trace;
void io_start(const char *label, const char *game);
void io_stop(const char *label);
void zcap_flush(const char *label);
void zcap_request(int frame);
#endif

#pragma GCC visibility pop
