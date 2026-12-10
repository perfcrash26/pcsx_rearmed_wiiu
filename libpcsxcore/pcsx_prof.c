/* pcsx_prof: see pcsx_prof.h */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "pcsx_prof.h"

static const char *const names[BP_NUM] = {
	"front", "cpu", "rec", "lint", "gte", "gpu", "spu", "cdr", "mdec", "dma", "io", "event", "hle", "vout", "aout", "input",
	"gsync",
};
static const char *const gwnames[GW_NUM] = { "xfer", "sync", "full", "scanout" };
static const char *const cnames[BC_NUM] = {
	"frames", "rec_blocks", "rec_inval", "gte_ops", "gpu_cmds", "gpu_dma_words", "gpu_vram_xfer", "spu_async",
	"cdr_sectors", "mdec_blocks", "dma_xfers", "io_reads", "io_writes", "irq_tests", "events", "hle_calls",
};

const char *bp_name(int b) { return b >= 0 && b < BP_NUM ? names[b] : "?"; }

#if defined(PCSX_PROF) && PCSX_PROF > 0

enum bp_bucket bp_cur = BP_FRONT;
int bp_on = 1;
void bp_enable(int on) { bp_on = on; }
int bp_enabled(void) { return bp_on; }
uint64_t bp_ticks[BP_NUM];
uint32_t bp_last;
uint32_t bp_cnt[BC_NUM];
#if PCSX_PROF >= 2
uint32_t bp_gpu_hist[256];
#endif
static uint32_t cnt_mark[BC_NUM];

#if !(defined(__powerpc__) || defined(__ppc__))
#if defined(__aarch64__)
/* arm64 hosts (an arm64 reference build): the virtual counter */
static inline uint64_t host_tsc(void) { uint64_t v; __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v)); return v; }
#else
#include <x86intrin.h>
static inline uint64_t host_tsc(void) { return __rdtsc(); }
#endif
uint32_t bp_now_host(void) { return (uint32_t)host_tsc(); }
static uint64_t cal_tsc, cal_ns;
static uint64_t host_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + ts.tv_nsec;
}
#endif

double bp_ticks_per_us(void)
{
#if defined(__powerpc__) || defined(__ppc__)
	return 248625000.0 / 4 / 1e6;	/* Wii U timebase: bus clock / 4 */
#else
	uint64_t ns = host_ns() - cal_ns;	/* TSC rate, measured since the first bp_reset */
	return ns > 1000000 ? (double)(host_tsc() - cal_tsc) * 1000.0 / ns : 3000.0;
#endif
}

static void cw_reset(void);
static void gw_reset(void);
static void gt_reset(void);
void bp_reset(void)
{
	gw_reset();
	gt_reset();
	cw_reset();
	memset(bp_ticks, 0, sizeof(bp_ticks));
	memset(bp_cnt, 0, sizeof(bp_cnt));
	memset(cnt_mark, 0, sizeof(cnt_mark));
#if PCSX_PROF >= 2
	memset(bp_gpu_hist, 0, sizeof(bp_gpu_hist));
#endif
#if !(defined(__powerpc__) || defined(__ppc__))
	if (!cal_ns) {
		cal_ns = host_ns();
		cal_tsc = host_tsc();
	}
#endif
	bp_last = bp_now();
}

void bp_snapshot(uint64_t out[BP_NUM])
{
	bp_switch(bp_cur);
	memcpy(out, bp_ticks, sizeof(bp_ticks));
}

int bp_current(void) { return bp_cur; }
const char *bp_level_name(void) { return PCSX_PROF >= 2 ? "buckets+counters" : "buckets"; }
void bp_run_begin(void) { bp_switch(BP_CPU); BC_INC(BC_FRAMES); }

uint64_t bp_gw_ticks[GW_NUM];
uint32_t bp_gw_n[GW_NUM];
static uint64_t gw_mark_t[GW_NUM];
static uint32_t gw_mark_n[GW_NUM];
static void gw_reset(void)
{
	memset(bp_gw_ticks, 0, sizeof(bp_gw_ticks));
	memset(bp_gw_n, 0, sizeof(bp_gw_n));
	memset(gw_mark_t, 0, sizeof(gw_mark_t));
	memset(gw_mark_n, 0, sizeof(gw_mark_n));
}

/* "gwait <label> xfer=ms/n sync=ms/n full=ms/n scanout=ms/n": waits on the GPU thread since the last call */
void bp_gwait_line(const char *label)
{
	char line[400];
	int len, r;
	len = snprintf(line, sizeof(line), "gwait %s", label);
	for (r = 0; r < GW_NUM; r++) {
		len += snprintf(line + len, sizeof(line) - len, " %s=%.1f/%u", gwnames[r],
				(bp_gw_ticks[r] - gw_mark_t[r]) / bp_ticks_per_us() / 1000, bp_gw_n[r] - gw_mark_n[r]);
		gw_mark_t[r] = bp_gw_ticks[r];
		gw_mark_n[r] = bp_gw_n[r];
	}
	blog("%s", line);
}
uint64_t bp_gt_ticks[GT_NUM];
static uint64_t gt_mark[GT_NUM];
static uint32_t gt_wall_mark;
static int gt_wall_valid;
static void gt_reset(void)
{
	memcpy(gt_mark, bp_gt_ticks, sizeof(gt_mark));	/* the GPU thread may be adding: mark, don't clear */
	gt_wall_mark = bp_now();
	gt_wall_valid = 1;
}

/* "gthr <label> a_draw=% a_flip=% a_waitb=% a_idle=% [b_draw=% b_waita=% b_idle=%]": GPU thread time since the last
 * call, as % of wall time (b_ only while split thread B ran). The first call only sets the mark. */
void bp_gthr_line(const char *label)
{
	uint64_t d[GT_NUM];
	uint32_t now = bp_now();
	double wall = (uint32_t)(now - gt_wall_mark), a_draw, b_draw;
	int r, valid = gt_wall_valid;
	for (r = 0; r < GT_NUM; r++) {
		d[r] = bp_gt_ticks[r] - gt_mark[r];
		gt_mark[r] = bp_gt_ticks[r];
	}
	gt_wall_mark = now;
	gt_wall_valid = 1;
	if (!valid || wall <= 0)
		return;
#define GT_PCT(t) ((t) * 100.0 / wall)
	a_draw = 100.0 - GT_PCT(d[GT_A_IDLE] + d[GT_A_SNAP] + d[GT_A_SWAIT]);
	b_draw = 100.0 - GT_PCT(d[GT_B_IDLE] + d[GT_B_WAIT]);
	if (d[GT_B_IDLE] + d[GT_B_WAIT])
		blog("gthr %s a_draw=%.1f a_flip=%.1f a_waitb=%.1f a_idle=%.1f b_draw=%.1f b_waita=%.1f b_idle=%.1f", label,
		     a_draw, GT_PCT(d[GT_A_SNAP]), GT_PCT(d[GT_A_SWAIT]), GT_PCT(d[GT_A_IDLE]),
		     b_draw, GT_PCT(d[GT_B_WAIT]), GT_PCT(d[GT_B_IDLE]));
	else
		blog("gthr %s a_draw=%.1f a_flip=%.1f a_waitb=%.1f a_idle=%.1f", label,
		     a_draw, GT_PCT(d[GT_A_SNAP]), GT_PCT(d[GT_A_SWAIT]), GT_PCT(d[GT_A_IDLE]));
#undef GT_PCT
}

uint64_t bp_cw_ticks[CW_NUM], bp_cdt_ticks;
uint32_t bp_cw_n[CW_NUM], bp_cdt_n, bp_cdt_max;
static uint64_t cw_mark_t[CW_NUM], cdt_mark_t;
static uint32_t cw_mark_n[CW_NUM], cdt_mark_n;
void bp_cdwait_line(const char *label)
{
	double tpm = bp_ticks_per_us() * 1000;
	blog("cdwait %s lock=%.1f/%u read=%.1f/%u cdthread=%.1f/%u max_ms=%.1f", label,
	     (bp_cw_ticks[CW_LOCK] - cw_mark_t[CW_LOCK]) / tpm, bp_cw_n[CW_LOCK] - cw_mark_n[CW_LOCK],
	     (bp_cw_ticks[CW_READ] - cw_mark_t[CW_READ]) / tpm, bp_cw_n[CW_READ] - cw_mark_n[CW_READ],
	     (bp_cdt_ticks - cdt_mark_t) / tpm, bp_cdt_n - cdt_mark_n, bp_cdt_max / tpm);
	memcpy(cw_mark_t, bp_cw_ticks, sizeof(cw_mark_t));
	memcpy(cw_mark_n, bp_cw_n, sizeof(cw_mark_n));
	cdt_mark_t = bp_cdt_ticks;
	cdt_mark_n = bp_cdt_n;
	bp_cdt_max = 0;
}
uint64_t bp_cdwait_ticks(void) { return bp_cw_ticks[CW_LOCK] + bp_cw_ticks[CW_READ]; }
static void cw_reset(void)
{
	memset(bp_cw_ticks, 0, sizeof(bp_cw_ticks));
	memset(bp_cw_n, 0, sizeof(bp_cw_n));
	memset(cw_mark_t, 0, sizeof(cw_mark_t));
	memset(cw_mark_n, 0, sizeof(cw_mark_n));
	bp_cdt_ticks = cdt_mark_t = 0;
	bp_cdt_n = cdt_mark_n = bp_cdt_max = 0;
}
void bp_run_end(void) { bp_switch(BP_FRONT); }

void bp_totals_line(const char *label)
{
	char line[900];
	int len, b;
	uint64_t total = 0;
	bp_switch(bp_cur);
	for (b = 0; b < BP_NUM; b++)
		total += bp_ticks[b];
	len = snprintf(line, sizeof(line), "prof %s total_ms=%.1f", label, total / bp_ticks_per_us() / 1000);
	for (b = 0; b < BP_NUM; b++)
		if (bp_ticks[b])
			len += snprintf(line + len, sizeof(line) - len, " %s=%.2f%%", names[b],
					bp_ticks[b] * 100.0 / (total ? total : 1));
	blog("%s", line);
}

void bp_counters_line(const char *label)
{
#if PCSX_PROF >= 2
	char line[900];
	int len, c;
	len = snprintf(line, sizeof(line), "ctr %s", label);
	for (c = 0; c < BC_NUM; c++) {
		len += snprintf(line + len, sizeof(line) - len, " %s=%u", cnames[c], bp_cnt[c] - cnt_mark[c]);
		cnt_mark[c] = bp_cnt[c];
	}
	blog("%s", line);
#else
	(void)label;
	(void)cnames;
#endif
}

struct bp_jit { uint32_t host, size, pc, seq; };
static struct bp_jit jit_tab[BP_JIT_MAX], jit_sorted[BP_JIT_MAX];
static uint32_t jit_n, jit_seq, jit_sorted_n;

void bp_jit_note(const void *host, uint32_t size, uint32_t pc)
{
	struct bp_jit *e = &jit_tab[jit_seq % BP_JIT_MAX];
	e->host = (uint32_t)(uintptr_t)host;
	e->size = size;
	e->pc = pc;
	e->seq = jit_seq++;
	if (jit_n < BP_JIT_MAX)
		jit_n++;
}

static int jit_cmp(const void *a, const void *b)
{
	const struct bp_jit *x = a, *y = b;
	if (x->host != y->host)
		return x->host < y->host ? -1 : 1;
	return x->seq < y->seq ? -1 : x->seq > y->seq;
}

void bp_jit_prepare(void)
{
	uint32_t i, o = 0;
	memcpy(jit_sorted, jit_tab, jit_n * sizeof(jit_tab[0]));
	qsort(jit_sorted, jit_n, sizeof(jit_sorted[0]), jit_cmp);
	/* the same host address reused: keep the newest block */
	for (i = 0; i < jit_n; i++) {
		if (o && jit_sorted[o - 1].host == jit_sorted[i].host)
			o--;
		jit_sorted[o++] = jit_sorted[i];
	}
	jit_sorted_n = o;
}

uint32_t bp_jit_lookup(uint32_t host, uint32_t *block_host)
{
	uint32_t lo = 0, hi = jit_sorted_n;
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		if (jit_sorted[mid].host <= host)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!lo)
		return 0;
	lo--;
	if (host - jit_sorted[lo].host >= jit_sorted[lo].size)
		return 0;
	if (block_host)
		*block_host = jit_sorted[lo].host;
	return jit_sorted[lo].pc;
}

uint32_t bp_jit_count(void) { return jit_seq; }

void bp_gpu_hist_line(const char *label)
{
#if PCSX_PROF >= 2
	char line[1200];
	int len = snprintf(line, sizeof(line), "gpuhist %s", label), c;
	for (c = 0; c < 256; c++)
		if (bp_gpu_hist[c])
			len += snprintf(line + len, sizeof(line) - len, " %02x:%u", c, bp_gpu_hist[c]);
	blog("%s", line);
#else
	(void)label;
#endif
}

#else /* no profiling: same interface, nothing measured */

void bp_gpu_hist_line(const char *label) { (void)label; }

void bp_jit_prepare(void) {}
uint32_t bp_jit_lookup(uint32_t host, uint32_t *block_host) { (void)host; (void)block_host; return 0; }
uint32_t bp_jit_count(void) { return 0; }


void bp_reset(void) {}
void bp_gwait_line(const char *label) { (void)label; (void)gwnames; }
void bp_gthr_line(const char *label) { (void)label; }
void bp_cdwait_line(const char *label) { (void)label; }
uint64_t bp_cdwait_ticks(void) { return 0; }
void bp_enable(int on) { (void)on; }
int bp_enabled(void) { return 0; }
void bp_snapshot(uint64_t out[BP_NUM]) { memset(out, 0, sizeof(uint64_t) * BP_NUM); }
double bp_ticks_per_us(void) { return 1; }
int bp_current(void) { return BP_CPU; }
const char *bp_level_name(void) { return "off"; }
void bp_run_begin(void) {}
void bp_run_end(void) {}
void bp_totals_line(const char *label) { (void)label; (void)cnames; }
void bp_counters_line(const char *label) { (void)label; }

#endif

void bp_config(const char *key, int value) { (void)key; (void)value; }
