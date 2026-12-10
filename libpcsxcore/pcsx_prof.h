/*
 * pcsx_prof: subsystem time buckets and event counters for performance measurement (pcsx_bench).
 *
 * Time is exclusive: one bucket is "current"; BP_ENTER(b) charges the time since the last switch to the
 * current bucket and makes b current, BP_LEAVE restores the previous one. So GPU work started by a CPU store
 * counts as GPU, not CPU. Time inside retro_run that no hook claims lands in BP_CPU (the default while
 * emulating); time outside retro_run is BP_FRONT.
 *
 * Build with -DPCSX_PROF=1 (buckets) or 2 (buckets + counters); WIIU_DIAG=1 (Wii U "Exp# diag" builds) sets 2.
 * Without it the hooks compile to nothing and pcsx_prof.c / pcsx_prof_hooks.c are not built: only the hooks and
 * bp_hook_plugins (a no-op then) may be used outside the bench.
 */
#ifndef PCSX_PROF_H
#define PCSX_PROF_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum bp_bucket {
	BP_FRONT = 0,	/* frontend, outside retro_run */
	BP_CPU,		/* R3000A execution: JIT code, interpreter, memory handlers not claimed below */
	BP_REC,		/* Lightrec: compiling, block lookup, invalidation */
	BP_LINT,	/* Lightrec's interpreter (first pass, blocks it won't compile) */
	BP_GTE,		/* GTE operations */
	BP_GPU,		/* GPU: command parsing, rasterising, VRAM transfers */
	BP_SPU,		/* SPU: mixing, reverb, ADPCM */
	BP_CDR,		/* CD-ROM: command handling, sector reads, CD-DA/XA */
	BP_MDEC,	/* MDEC decoding */
	BP_DMA,		/* DMA controller (outside the GPU/SPU/MDEC work it starts) */
	BP_IO,		/* hardware register reads/writes not claimed above */
	BP_EVENT,	/* root counters, interrupts, event scheduler */
	BP_HLE,		/* HLE BIOS */
	BP_VOUT,	/* frame output to the frontend (colour conversion, video_cb) */
	BP_AOUT,	/* audio output to the frontend */
	BP_INPUT,	/* pad polling */
	BP_GSYNC,	/* emulation thread blocked on the async GPU thread (gpu_async.c waits) */
	BP_NUM
};

enum bp_counter {
	BC_FRAMES = 0,
	BC_REC_BLOCKS,		/* blocks compiled */
	BC_REC_INVAL,		/* code invalidations */
	BC_GTE_OPS,		/* GTE commands */
	BC_GPU_CMDS,		/* GPU GP0 primitives */
	BC_GPU_DMA_WORDS,	/* words through GPU DMA */
	BC_GPU_VRAM_XFER,	/* VRAM uploads/downloads */
	BC_SPU_ASYNC,		/* SPU mix calls */
	BC_CDR_SECTORS,		/* sectors read */
	BC_MDEC_BLOCKS,		/* MDEC macroblocks */
	BC_DMA_XFERS,		/* DMA transfers started */
	BC_IO_READS,		/* HW register reads */
	BC_IO_WRITES,		/* HW register writes */
	BC_IRQS,		/* irq_test calls (every interpreter branch) */
	BC_EVENTS,		/* event handlers run (CD, DMA, SPU, counters...) */
	BC_HLE_CALLS,		/* HLE BIOS calls */
	BC_NUM
};

#if defined(PCSX_PROF) && PCSX_PROF > 0

extern enum bp_bucket bp_cur;
extern uint64_t bp_ticks[BP_NUM];
extern uint32_t bp_last;
extern uint32_t bp_cnt[BC_NUM];
extern int bp_on;	/* runtime switch (bp_enable): off, every hook is a load and a branch */

static inline uint32_t bp_now(void)
{
#if defined(PCSX_PROF_OSTICK)
	/* Cemu builds: Cemu's mftb doesn't give usable deltas; coreinit's tick (same timebase) does */
	extern uint32_t OSGetSystemTick(void);
	return OSGetSystemTick();
#elif defined(__powerpc__) || defined(__ppc__)
	uint32_t t;
	__asm__ volatile("mftb %0" : "=r"(t));
	return t;
#else
	extern uint32_t bp_now_host(void);
	return bp_now_host();
#endif
}

static inline enum bp_bucket bp_switch(enum bp_bucket b)
{
	enum bp_bucket prev = bp_cur;
	uint32_t t;
	if (__builtin_expect(!bp_on, 0))
		return prev;
	t = bp_now();
	bp_ticks[prev] += (uint32_t)(t - bp_last);
	bp_last = t;
	bp_cur = b;
	return prev;
}

#define BP_ENTER(b)	enum bp_bucket bp_saved_ = bp_switch(b)
#define BP_LEAVE()	((void)bp_switch(bp_saved_))
#define BP_SET(b)	((void)bp_switch(b))
static inline void bp_restore_(enum bp_bucket *saved) { bp_switch(*saved); }
/* whole-function scope: the previous bucket comes back on every return */
#define BP_SCOPE(b)	enum bp_bucket bp_scope_ __attribute__((cleanup(bp_restore_), unused)) = bp_switch(b)
#if PCSX_PROF >= 2
#define BC_ADD(c, n)	((void)(bp_on && (bp_cnt[c] += (n))))
#else
#define BC_ADD(c, n)	((void)0)
#endif

#else

#define BP_ENTER(b)	((void)0)
#define BP_LEAVE()	((void)0)
#define BP_SET(b)	((void)0)
#define BP_SCOPE(b)	((void)0)
#define BC_ADD(c, n)	((void)0)

#endif

#define BC_INC(c)	BC_ADD(c, 1)

/* why the emulation thread waited on the GPU thread (BP_GSYNC split) */
enum bp_gwait { GW_XFER = 0, GW_SYNC, GW_FULL, GW_SCANOUT, GW_NUM };
#if defined(PCSX_PROF) && PCSX_PROF > 0
extern uint64_t bp_gw_ticks[GW_NUM];
extern uint32_t bp_gw_n[GW_NUM];
#define BP_GWAIT_BEGIN()	uint32_t bp_gw_t0_ = bp_on ? bp_now() : 0; BP_ENTER(BP_GSYNC)
#define BP_GWAIT_END(r)	do { BP_LEAVE(); if (bp_on) { bp_gw_ticks[r] += (uint32_t)(bp_now() - bp_gw_t0_); bp_gw_n[r]++; } } while (0)
#else
#define BP_GWAIT_BEGIN()	((void)0)
#define BP_GWAIT_END(r)	((void)0)
#endif
void bp_gwait_line(const char *label);	/* logs "gwait" since the last call */

/* GPU thread time (gpu_async.c): thread A idle (no commands), in the flip callback (frame copy handoff), waiting for
 * split thread B; thread B idle, waiting for A. The rest of each thread's time is drawing and other commands. */
enum bp_gthr { GT_A_IDLE = 0, GT_A_SNAP, GT_A_SWAIT, GT_B_IDLE, GT_B_WAIT, GT_NUM };
#if defined(PCSX_PROF) && PCSX_PROF > 0
extern uint64_t bp_gt_ticks[GT_NUM];
#define BP_GT_BEGIN()	uint32_t bp_gt_t0_ = bp_on ? bp_now() : 0
#define BP_GT_END(r)	do { if (bp_on) bp_gt_ticks[r] += (uint32_t)(bp_now() - bp_gt_t0_); } while (0)
#else
#define BP_GT_BEGIN()	((void)0)
#define BP_GT_END(r)	((void)0)
#endif
void bp_gthr_line(const char *label);	/* logs "gthr" (% of wall time) since the last call */

/* disc data (cdrom-async.c): the emulation thread waiting for the prefetching CD thread (CW_LOCK) or reading a
 * sector itself (CW_READ, a prefetch miss), and the CD thread's own sector reads (the SD time hides there) */
enum bp_cdwait { CW_LOCK = 0, CW_READ, CW_NUM };
#if defined(PCSX_PROF) && PCSX_PROF > 0
extern uint64_t bp_cw_ticks[CW_NUM], bp_cdt_ticks;
extern uint32_t bp_cw_n[CW_NUM], bp_cdt_n, bp_cdt_max;
static inline uint32_t bp_cw_now(void) { return bp_on ? bp_now() : 0; }
static inline void bp_cw_add(int r, uint32_t t0)
{
	if (bp_on) {
		bp_cw_ticks[r] += (uint32_t)(bp_now() - t0);
		bp_cw_n[r]++;
	}
}
static inline void bp_cdt_add(uint32_t t0)	/* CD thread */
{
	if (bp_on) {
		uint32_t d = bp_now() - t0;
		bp_cdt_ticks += d;
		bp_cdt_n++;
		if (d > bp_cdt_max)
			bp_cdt_max = d;
	}
}
#else
static inline uint32_t bp_cw_now(void) { return 0; }
static inline void bp_cw_add(int r, uint32_t t0) { (void)r; (void)t0; }
static inline void bp_cdt_add(uint32_t t0) { (void)t0; }
#endif
void bp_cdwait_line(const char *label);	/* "cdwait <label> lock=ms/n read=ms/n cdthread=ms/n max_ms=.." since the last call */
uint64_t bp_cdwait_ticks(void);		/* CW_LOCK + CW_READ ticks so far (per-frame differences) */

/* GPU primitive histogram by GP0 command byte (level 2) */
#if defined(PCSX_PROF) && PCSX_PROF >= 2
extern uint32_t bp_gpu_hist[256];
#define BP_GPU_CMD(cmd)	((void)(bp_on && (bp_gpu_hist[(cmd) & 0xff]++, bp_cnt[BC_GPU_CMDS]++)))
#else
#define BP_GPU_CMD(cmd)	((void)0)
#endif
void bp_gpu_hist_line(const char *label);	/* logs "gpuhist" since bp_reset */

/* JIT block table: each compiled block's host code range and PS1 address, so PC samples that land in
 * generated code can be charged to PS1 blocks (ring of the newest BP_JIT_MAX blocks) */
#define BP_JIT_MAX 32768
#if defined(PCSX_PROF) && PCSX_PROF > 0
void bp_jit_note(const void *host, uint32_t size, uint32_t pc);
#define BP_JIT_NOTE(host, size, pc)	bp_jit_note((host), (size), (pc))
#else
#define BP_JIT_NOTE(host, size, pc)	((void)0)
#endif
/* frontend: prepare lookups (sorts a copy), then map host addresses; returns 0 when not in a known block */
void bp_jit_prepare(void);
uint32_t bp_jit_lookup(uint32_t host, uint32_t *block_host);
uint32_t bp_jit_count(void);

/* frontend side (always available) */
void bp_reset(void);
void bp_enable(int on);	/* runtime on/off (instrumented builds; default on) */
int bp_enabled(void);
void bp_snapshot(uint64_t out[BP_NUM]);		/* bucket ticks so far (charges the running interval) */
double bp_ticks_per_us(void);
const char *bp_name(int b);
const char *bp_level_name(void);
int bp_current(void);
void bp_config(const char *key, int value);
void bp_run_begin(void);	/* retro_run entry: BP_FRONT -> BP_CPU */
void bp_run_end(void);		/* retro_run exit: -> BP_FRONT */
void bp_totals_line(const char *label);	/* logs "prof" totals since bp_reset */
void bp_counters_line(const char *label);	/* logs "ctr" counters since the last call */
#if defined(PCSX_PROF) && PCSX_PROF > 0
void bp_hook_plugins(void);	/* wrap the GPU/SPU plugin entry points (after LoadPlugins) */
#else
static inline void bp_hook_plugins(void) { }
#endif

/* the frontend's logger, used by the lines above */
void blog(const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif
